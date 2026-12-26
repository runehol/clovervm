#include "jit/register_allocator.h"
#include "jit_assignment_test_support.h"
#include "test_helpers.h"

#include "jit/aarch64_allocation_constraints.h"
#include "jit/aarch64_transition.h"
#include "jit/allocation_publication.h"
#include "jit/compilation_session.h"
#include "jit/emission_assignments.h"
#include "jit/graph_builder.h"
#include "jit/materializer_composition.h"
#include "jit/side_exit_lowering.h"
#include "runtime/trusted_handler.h"

#include <gtest/gtest.h>

#include <array>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using test_support::HandAssignedLocations;

        Result<RegisterAllocatedCFG, RegisterAllocationError>
        allocate_and_materialize(CompilationSession &session,
                                 const ControlFlowGraph &graph,
                                 const AllocationConstraints &constraints)
        {
            auto published = CL_TRY(allocate_registers(graph, constraints));
            auto [materialized, overlay] =
                materialize_cfg(session, graph, published.transfers(),
                                constraints.target().materialization_scratch());
            const uint32_t extent = published.managed_frame_spill_extent();
            return Result<RegisterAllocatedCFG, RegisterAllocationError>::ok(
                {materialized,
                 {std::move(published).take_occurrences(), std::move(overlay)},
                 extent});
        }

        constexpr PhysicalRegister x0(RegisterClass::GPR, 0);
        constexpr PhysicalRegister x1(RegisterClass::GPR, 1);
        constexpr PhysicalRegister x2(RegisterClass::GPR, 2);
        constexpr PhysicalRegister v0(RegisterClass::SIMD, 0);
        constexpr PhysicalRegister v1(RegisterClass::SIMD, 1);

        Value allocator_test_trusted_handler(ThreadState *, Value value)
        {
            return value;
        }

        TrustedHandlerTarget allocator_test_trusted_target()
        {
            return erase_trusted_handler_target(allocator_test_trusted_handler);
        }

        LocationRequirement fixed(PhysicalRegister reg)
        {
            return LocationRequirement::fixed(PhysicalLocation::reg(reg));
        }

        TaggedValueRef emplace_constant(GraphBuilder &builder, Block *block,
                                        Value value)
        {
            return TaggedValueRef(
                builder.emplace_instruction<ConstInstruction>(block, value));
        }

        constexpr std::array default_gprs = {x0, x1, x2};

        AllocationTarget allocator_test_target(
            std::span<const PhysicalRegister> gprs = default_gprs,
            std::span<const PhysicalRegister> simds = {})
        {
            constexpr ScratchPair gpr_scratch{{RegisterClass::GPR, 16},
                                              {RegisterClass::GPR, 17}};
            constexpr ScratchPair simd_scratch{{RegisterClass::SIMD, 30},
                                               {RegisterClass::SIMD, 31}};
            return {{RegisterClass::GPR, gprs, gpr_scratch},
                    {RegisterClass::SIMD, simds, simd_scratch}};
        }

        AllocationConstraints gpr_constraints(
            std::span<const PhysicalRegister> registers,
            std::vector<InstructionAllocationConstraints> overrides = {})
        {
            return AllocationConstraints(allocator_test_target(registers),
                                         std::move(overrides));
        }

        InstructionAllocationConstraints
        trusted_call_constraints(TrustedHandlerCallInstruction call)
        {
            RegisterSet clobbers;
            clobbers.insert(x1);
            return InstructionAllocationConstraints(
                call,
                {{TrustedHandlerCallInstruction::arguments_operand_index,
                  AccessTiming::Early,
                  LocationRequirement::fixed_operand_copy(x1)}},
                ResultConstraint{AccessTiming::Late, fixed(x0)}, {}, clobbers,
                CallLocalSpillPolicy::Allow);
        }

        AllocationConstraints allocator_test_constraints(
            std::initializer_list<Instruction> entry_parameters,
            BareReturnInstruction return_instruction,
            std::optional<Instruction> instruction_with_temporary =
                std::nullopt)
        {
            std::vector<InstructionAllocationConstraints> overrides;
            size_t parameter_index = 0;
            for(Instruction parameter: entry_parameters)
            {
                overrides.emplace_back(
                    parameter, std::vector<ProgramValueUseConstraint>{},
                    ResultConstraint{
                        AccessTiming::Late,
                        fixed(PhysicalRegister(RegisterClass::GPR,
                                               parameter_index++))});
            }
            overrides.emplace_back(
                return_instruction,
                std::vector<ProgramValueUseConstraint>{
                    {BareReturnInstruction::return_value_operand_index,
                     AccessTiming::Early, fixed(x0)}});
            if(instruction_with_temporary.has_value())
            {
                overrides.emplace_back(
                    *instruction_with_temporary,
                    std::vector<ProgramValueUseConstraint>{}, std::nullopt,
                    std::vector<TemporaryConstraint>{
                        TemporaryConstraint(LocationRequirement::any_register(
                            RegisterClass::GPR))});
            }
            return AllocationConstraints(allocator_test_target(),
                                         std::move(overrides));
        }

        InstructionAllocationConstraints fixed_result(Instruction instruction,
                                                      PhysicalRegister reg)
        {
            return InstructionAllocationConstraints(
                instruction, {},
                ResultConstraint{AccessTiming::Late, fixed(reg)});
        }

        void expect_register_move(Instruction instruction,
                                  PhysicalRegister destination,
                                  PhysicalRegister source)
        {
            ASSERT_EQ(InstructionKind::RegisterMove, instruction.kind());
            auto move = instruction.as<RegisterMoveInstruction>();
            EXPECT_EQ(destination, move.destination());
            EXPECT_EQ(source, move.source());
        }

        void
        expect_separate_spill_slots(const ControlFlowGraph &graph,
                                    const AllocationConstraints &constraints,
                                    InstructionId boundary,
                                    RegisterClass reload_class)
        {
            auto problem = prepare_register_allocation(graph, constraints);
            ASSERT_TRUE(problem);
            auto allocation = assign_bundles(problem.value(), constraints);
            ASSERT_TRUE(allocation);
            auto layout = AllocationFrameLayout::create(
                graph, allocation.value().spill_slot_count());
            ASSERT_TRUE(layout);
            auto published = publish_allocation(
                problem.value(), allocation.value(), layout.value());

            auto phases = published.transfers().before(boundary);
            ASSERT_EQ(1u, phases.size());
            std::optional<int32_t> reload;
            std::optional<int32_t> store;
            for(const Transfer &transfer: phases.front().get())
            {
                if(register_class(transfer.type) == reload_class &&
                   transfer.source.is_stack())
                {
                    reload = transfer.source.stack().byte_offset();
                }
                if(register_class(transfer.type) == RegisterClass::GPR &&
                   transfer.destination.is_stack())
                {
                    store = transfer.destination.stack().byte_offset();
                }
            }
            ASSERT_TRUE(reload);
            ASSERT_TRUE(store);
            ASSERT_NE(*reload, *store);
            verify_published_allocation(graph, problem.value(),
                                        allocation.value(), constraints,
                                        published);
        }

        // Give each endpoint its own bundle so aliases only become visible
        // through the resolved physical locations.
        void verify_transfers(
            const ControlFlowGraph &graph,
            std::initializer_list<std::pair<TransferPoint, Transfer>> transfers)
        {
            BundleTransferSchedule native;
            std::vector<LiveBundle> bundles;
            std::vector<ProgramLocation> locations;
            for(const auto &[point, transfer]: transfers)
            {
                auto source = BundleId(bundles.size());
                for(auto location: {transfer.source, transfer.destination})
                {
                    bundles.push_back(
                        {register_class(transfer.type), {}, {}, 0, 0});
                    locations.push_back(ProgramLocation::physical(location));
                }
                native.add(point, {source, BundleId(bundles.size() - 1)});
            }
            PreparedAllocationProblem problem({}, {}, {}, {}, {}, {}, {}, {});
            RegisterAllocationResult allocation(
                std::move(bundles),
                BundleLocationAssignments(std::move(locations)),
                std::move(native), {}, 0);
            auto layout = AllocationFrameLayout::create(graph, 0);
            ASSERT_TRUE(layout);
            auto published =
                publish_allocation(problem, allocation, layout.value());
            constexpr std::array simds = {v0, v1};
            AllocationConstraints constraints(
                allocator_test_target(default_gprs, simds), {});
            verify_published_allocation(graph, problem, allocation, constraints,
                                        published);
        }
    }  // namespace

    TEST(JitRegisterAllocator, ComputesMinimumInstructionLivenessCoverage)
    {
        LivenessPosition early(10);

        LivenessRange early_use = minimum_liveness_coverage(
            early, OccurrenceKind::Use, AccessTiming::Early);
        EXPECT_EQ(10u, early_use.start.value());
        EXPECT_EQ(11u, early_use.end.value());

        LivenessRange late_use = minimum_liveness_coverage(
            early, OccurrenceKind::Use, AccessTiming::Late);
        EXPECT_EQ(10u, late_use.start.value());
        EXPECT_EQ(12u, late_use.end.value());

        LivenessRange early_def = minimum_liveness_coverage(
            early, OccurrenceKind::Def, AccessTiming::Early);
        EXPECT_EQ(10u, early_def.start.value());
        EXPECT_EQ(12u, early_def.end.value());

        LivenessRange late_def = minimum_liveness_coverage(
            early, OccurrenceKind::Def, AccessTiming::Late);
        EXPECT_EQ(11u, late_def.start.value());
        EXPECT_EQ(12u, late_def.end.value());
    }

    TEST(JitRegisterAllocator, SortsLiveRangeReferencesByPosition)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        AndSMIInstruction operation =
            builder.emplace_instruction<AndSMIInstruction>(
                entry, TaggedValueRef(parameter), TaggedValueRef(parameter));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(operation));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(operation,
                               std::vector<ProgramValueUseConstraint>{
                                   {0, AccessTiming::Late, fixed(x0)},
                                   {1, AccessTiming::Early, fixed(x0)}});
        constexpr std::array registers = {x0};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);

        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        const LiveRange &range = prepared.live_ranges().front();
        ASSERT_EQ(3u, range.occurrences.size());
        EXPECT_EQ(
            LivenessPosition(1),
            prepared.occurrences()[range.occurrences[0].value()].position);
        EXPECT_EQ(
            LivenessPosition(2),
            prepared.occurrences()[range.occurrences[1].value()].position);
        EXPECT_EQ(
            LivenessPosition(3),
            prepared.occurrences()[range.occurrences[2].value()].position);
        ASSERT_EQ(2u, range.fixed_constraints.size());
        EXPECT_EQ(
            LivenessPosition(2),
            prepared.fixed_constraints()[range.fixed_constraints[0].value()]
                .position);
        EXPECT_EQ(
            LivenessPosition(3),
            prepared.fixed_constraints()[range.fixed_constraints[1].value()]
                .position);
    }

    TEST(JitRegisterAllocator, AllocatesAndMaterializesGraph)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();
        AllocationConstraints constraints =
            allocator_test_constraints({parameter}, return_instruction);

        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        EXPECT_EQ(IRLevel::Machine, output.graph->ir_level());
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  assignments.result(parameter.id()));
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  assignments.input(
                      return_instruction,
                      BareReturnInstruction::return_value_operand_index));
    }

    TEST(JitRegisterAllocator,
         MaterializesSideExitArgumentsWithoutRewritingSideExitInputs)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(parameter)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{7});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();

        SunkInstructionIds sunk = select_side_exit_sunk_instructions(*graph);
        auto lowering = lower_side_exits(session, *graph, sunk);
        ASSERT_TRUE(lowering);
        ASSERT_TRUE(std::move(lowering).value());

        ASSERT_EQ(1u, entry->instructions().size());
        ResumeInInterpreterWithSideExitInstruction owner =
            entry->instruction_at(0)
                .as<ResumeInInterpreterWithSideExitInstruction>();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(owner,
                               std::vector<ProgramValueUseConstraint>{
                                   {ResumeInInterpreterWithSideExitInstruction::
                                        side_exit_arguments_operand_index,
                                    AccessTiming::Late, fixed(x1)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        const Block *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(2u, rebuilt->instructions().size());
        expect_register_move(rebuilt->instruction_at(0), x1, x0);
        EXPECT_EQ(owner.id(), rebuilt->instruction_at(1).id());
        ASSERT_EQ(1u, owner.side_exit_arguments().size());
        EXPECT_EQ(parameter.id(),
                  owner.side_exit_arguments()[0].instruction_id());
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  assignments.result(parameter.id()));
        EXPECT_EQ(
            PhysicalLocation::reg(x1),
            assignments.input(owner, owner.side_exit_arguments_operand_index));

        const SideExitRegion &region =
            output.graph->storage()->side_exit_region(owner.side_exit_region());
        ASSERT_EQ(1u, region.parameter_ids().size());
        ExitToInterpreterInstruction retained_exit =
            region.instruction_at(0).as<ExitToInterpreterInstruction>();
        ASSERT_EQ(1u, retained_exit.captured_values().size());
        EXPECT_EQ(region.parameter_ids()[0],
                  retained_exit.captured_values()[0].instruction_id());
    }

    TEST(JitRegisterAllocator, PreparesRepresentativeOneBlockProblem)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef lhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef rhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef result(
            builder.emplace_instruction<AndSMIInstruction>(entry, lhs, rhs));
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints = allocator_test_constraints(
            {builder.storage()->instruction(lhs.instruction_id()),
             builder.storage()->instruction(rhs.instruction_id())},
            return_instruction);
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_EQ(1u, prepared.block_ranges().size());
        EXPECT_EQ(0u, prepared.block_ranges()[0].range.start.value());
        EXPECT_EQ(8u, prepared.block_ranges()[0].range.end.value());
        ASSERT_EQ(3u, prepared.live_ranges().size());
        ASSERT_EQ(3u, prepared.bundles().size());
        ASSERT_EQ(6u, prepared.occurrences().size());
        ASSERT_EQ(3u, prepared.fixed_constraints().size());

        EXPECT_EQ(1u, prepared.live_ranges()[0].range.start.value());
        EXPECT_EQ(3u, prepared.live_ranges()[0].range.end.value());
        EXPECT_EQ(1u, prepared.live_ranges()[1].range.start.value());
        EXPECT_EQ(3u, prepared.live_ranges()[1].range.end.value());
        EXPECT_EQ(3u, prepared.live_ranges()[2].range.start.value());
        EXPECT_EQ(5u, prepared.live_ranges()[2].range.end.value());
        EXPECT_EQ(3500u, prepared.bundles()[0].spill_weight);
        EXPECT_EQ(3500u, prepared.bundles()[1].spill_weight);
        EXPECT_EQ(3500u, prepared.bundles()[2].spill_weight);

        EXPECT_EQ("allocation {\n"
                  "  bb0 [0, 8) {loop_depth = 0} {\n"
                  "    occurrences {\n"
                  "      1 o0 def l0 result(%0) {fixed = x0, weight = 5000}\n"
                  "      1 o1 def l1 result(%1) {fixed = x1, weight = 5000}\n"
                  "      2 o2 use l0 operand(%2, 0) {weight = 2000}\n"
                  "      2 o3 use l1 operand(%2, 1) {weight = 2000}\n"
                  "      3 o4 def l2 result(%2) {weight = 4000}\n"
                  "      4 o5 use l2 operand(i3, 0) {fixed = x0, weight = "
                  "3000}\n"
                  "    }\n"
                  "\n"
                  "    ranges {\n"
                  "      l0 gpr [1, 3) {origin = %0, occurrences = [o0, o2], "
                  "fixed = [o0:x0]}\n"
                  "      l1 gpr [1, 3) {origin = %1, occurrences = [o1, o3], "
                  "fixed = [o1:x1]}\n"
                  "      l2 gpr [3, 5) {origin = %2, occurrences = [o4, o5], "
                  "fixed = [o5:x0]}\n"
                  "    }\n"
                  "  }\n"
                  "\n"
                  "  bundles {\n"
                  "    b0 gpr [[1, 3):l0] {fixed = [o0:x0], priority = 2, "
                  "spill_weight = 3500}\n"
                  "    b1 gpr [[1, 3):l1] {fixed = [o1:x1], priority = 2, "
                  "spill_weight = 3500}\n"
                  "    b2 gpr [[3, 5):l2] {fixed = [o5:x0], priority = 2, "
                  "spill_weight = 3500}\n"
                  "  }\n"
                  "}\n",
                  format_prepared_allocation(prepared));
    }

    TEST(JitRegisterAllocator,
         KeepsEdgeArgumentsAndBlockParametersInSeparateLocalRanges)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        builder.set_loop_depth(entry, 2);

        TaggedValueRef value =
            emplace_constant(builder, entry, Value::from_smi(7));
        std::array<ProgramValueRef, 1> arguments = {value};
        BlockEdge *edge = builder.make_block_edge(
            entry, exit, std::span<const ProgramValueRef>(arguments));
        UnconditionalBranchInstruction branch =
            builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                        edge);
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(exit));
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(exit, parameter);
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            allocator_test_constraints({}, return_instruction, branch);
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_EQ(2u, prepared.block_ranges().size());
        EXPECT_EQ(0u, prepared.block_ranges()[0].range.start.value());
        EXPECT_EQ(8u, prepared.block_ranges()[0].range.end.value());
        EXPECT_EQ(8u, prepared.block_ranges()[1].range.start.value());
        EXPECT_EQ(14u, prepared.block_ranges()[1].range.end.value());

        ASSERT_EQ(3u, prepared.live_ranges().size());
        EXPECT_EQ(entry, prepared.live_ranges()[0].block);
        EXPECT_EQ(3u, prepared.live_ranges()[0].range.start.value());
        EXPECT_EQ(7u, prepared.live_ranges()[0].range.end.value());
        EXPECT_EQ(entry, prepared.live_ranges()[1].block);
        EXPECT_EQ(LiveRangeOrigin::Kind::Temporary,
                  prepared.live_ranges()[1].origin.kind());
        EXPECT_EQ(4u, prepared.live_ranges()[1].range.start.value());
        EXPECT_EQ(6u, prepared.live_ranges()[1].range.end.value());
        EXPECT_EQ(exit, prepared.live_ranges()[2].block);
        EXPECT_EQ(9u, prepared.live_ranges()[2].range.start.value());
        EXPECT_EQ(11u, prepared.live_ranges()[2].range.end.value());

        ASSERT_EQ(2u, prepared.live_ranges()[0].occurrences.size());
        OccurrenceId edge_use = prepared.live_ranges()[0].occurrences.back();
        EXPECT_EQ(6u,
                  prepared.occurrences()[edge_use.value()].position.value());
        EXPECT_EQ(OccurrenceAnchor::Kind::BlockEdgeArgument,
                  prepared.occurrences()[edge_use.value()].anchor.kind());
        EXPECT_FALSE(
            prepared.occurrences()[edge_use.value()].register_required);
        EXPECT_EQ(0u, prepared.occurrences()[edge_use.value()].spill_weight);

        OccurrenceId parameter_definition =
            prepared.live_ranges()[2].occurrences.front();
        EXPECT_FALSE(prepared.occurrences()[parameter_definition.value()]
                         .register_required);
        EXPECT_EQ(
            0u,
            prepared.occurrences()[parameter_definition.value()].spill_weight);

        ASSERT_EQ(1u, prepared.bundle_affinities().size());
        const BundleAffinity &affinity = prepared.bundle_affinities().front();
        EXPECT_EQ(BundleAffinityKind::BlockEdge, affinity.kind);
        EXPECT_EQ(edge, affinity.edge);
        EXPECT_EQ(0u, affinity.argument_index);
        EXPECT_EQ(edge_use, affinity.source);
        EXPECT_EQ(parameter_definition, affinity.destination);

        ASSERT_EQ(2u, prepared.bundles().size());
        EXPECT_EQ(2u, prepared.bundles()[0].fragments.size());
        EXPECT_EQ(LiveRangeId(0), prepared.bundles()[0].fragments[0].source);
        EXPECT_EQ(LiveRangeId(2), prepared.bundles()[0].fragments[1].source);
    }

    TEST(JitRegisterAllocator, SchedulesUncoalescedBlockEdgeTransfer)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();

        ConstInstruction value = builder.emplace_instruction<ConstInstruction>(
            entry, Value::from_smi(7));
        std::array<ProgramValueRef, 1> arguments = {TaggedValueRef(value)};
        BlockEdge *edge = builder.make_block_edge(entry, exit, arguments);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(exit);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                exit, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(value, std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x1)});
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x1)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        ASSERT_EQ(2u, prepared.bundles().size());

        auto allocation_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(allocation_result);
        RegisterAllocationResult allocation =
            std::move(allocation_result).value();

        ASSERT_EQ(1u, allocation.transfers().sets().size());
        const BundleTransferSet &set = allocation.transfers().sets().front();
        EXPECT_EQ(TransferPoint::block_edge(edge), set.point);
        ASSERT_EQ(1u, set.transfers.size());
        EXPECT_EQ(x0, allocation.locations()
                          .location_for(set.transfers.front().source)
                          .reg());
        EXPECT_EQ(x1, allocation.locations()
                          .location_for(set.transfers.front().destination)
                          .reg());
    }

    TEST(JitRegisterAllocator, RepeatedBlockEdgeAffinityMergeIsIdempotent)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();

        TaggedValueRef value =
            emplace_constant(builder, entry, Value::from_smi(7));
        std::array<ProgramValueRef, 1> arguments = {value};
        BlockEdge *true_edge = builder.make_block_edge(entry, exit, arguments);
        BlockEdge *false_edge = builder.make_block_edge(entry, exit, arguments);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, value, true_edge, false_edge);
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(exit);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                exit, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            allocator_test_constraints({}, return_instruction);
        auto prepared_result = prepare_register_allocation(*graph, constraints);

        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        ASSERT_EQ(2u, prepared.bundle_affinities().size());
        ASSERT_EQ(1u, prepared.bundles().size());
        ASSERT_EQ(2u, prepared.bundles().front().fragments.size());
        EXPECT_EQ(LiveRangeId(0),
                  prepared.bundles().front().fragments[0].source);
        EXPECT_EQ(LiveRangeId(1),
                  prepared.bundles().front().fragments[1].source);
    }

    TEST(JitRegisterAllocator, AssignsRepresentativeBundles)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef lhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef rhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef result(
            builder.emplace_instruction<AndSMIInstruction>(entry, lhs, rhs));
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints = allocator_test_constraints(
            {builder.storage()->instruction(lhs.instruction_id()),
             builder.storage()->instruction(rhs.instruction_id())},
            return_instruction);
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        const BundleLocationAssignments &assignments = allocation.locations();

        ASSERT_EQ(3u, assignments.size());
        EXPECT_EQ(x0, assignments.location_for(BundleId(0)).reg());
        EXPECT_EQ(x1, assignments.location_for(BundleId(1)).reg());
        EXPECT_EQ(x0, assignments.location_for(BundleId(2)).reg());
        EXPECT_EQ("assignments {\n"
                  "  b0 = x0\n"
                  "  b1 = x1\n"
                  "  b2 = x0\n"
                  "}\n",
                  format_bundle_assignments(assignments));
    }

    TEST(JitRegisterAllocator, FindsOverlapBetweenSortedBundleFragments)
    {
        LiveBundle lhs{
            RegisterClass::GPR,
            {{{LivenessPosition(0), LivenessPosition(2)}, LiveRangeId(0)},
             {{LivenessPosition(4), LivenessPosition(6)}, LiveRangeId(1)},
             {{LivenessPosition(10), LivenessPosition(12)}, LiveRangeId(2)}},
            {},
            0,
            0};
        LiveBundle abutting{
            RegisterClass::GPR,
            {{{LivenessPosition(2), LivenessPosition(4)}, LiveRangeId(3)},
             {{LivenessPosition(6), LivenessPosition(10)}, LiveRangeId(4)},
             {{LivenessPosition(12), LivenessPosition(14)}, LiveRangeId(5)}},
            {},
            0,
            0};
        LiveBundle overlapping{
            RegisterClass::GPR,
            {{{LivenessPosition(2), LivenessPosition(4)}, LiveRangeId(6)},
             {{LivenessPosition(6), LivenessPosition(11)}, LiveRangeId(7)}},
            {},
            0,
            0};

        EXPECT_FALSE(bundles_overlap(lhs, abutting));
        EXPECT_FALSE(bundles_overlap(abutting, lhs));
        EXPECT_TRUE(bundles_overlap(lhs, overlapping));
        EXPECT_TRUE(bundles_overlap(overlapping, lhs));
    }

    TEST(JitRegisterAllocator,
         UsesAllocationOrderAndAllowsAbuttingRangesToShareARegister)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef lhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef rhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef result(
            builder.emplace_instruction<AndSMIInstruction>(entry, lhs, rhs));
        builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();

        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints = gpr_constraints(registers);
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        const BundleLocationAssignments &assignments = allocation.locations();

        EXPECT_EQ(x0, assignments.location_for(BundleId(0)).reg());
        EXPECT_EQ(x1, assignments.location_for(BundleId(1)).reg());
        EXPECT_EQ(x0, assignments.location_for(BundleId(2)).reg());
    }

    TEST(JitRegisterAllocator, AssignsLargerBundlesFirst)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef short_lived =
            emplace_constant(builder, entry, Value::from_smi(1));
        TaggedValueRef long_lived =
            emplace_constant(builder, entry, Value::from_smi(2));
        builder.emplace_instruction<AndSMIInstruction>(entry, short_lived,
                                                       short_lived);
        for(size_t index = 0; index < 4; ++index)
        {
            builder.emplace_instruction<UninitializedInstruction>(entry);
        }
        builder.emplace_instruction<BareReturnInstruction>(entry, long_lived);
        ControlFlowGraph *graph = builder.finalize();

        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints = gpr_constraints(registers);
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_GT(prepared.bundles()[1].allocation_priority,
                  prepared.bundles()[0].allocation_priority);
        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        const BundleLocationAssignments &assignments = allocation.locations();

        EXPECT_EQ(x1, assignments.location_for(BundleId(0)).reg());
        EXPECT_EQ(x0, assignments.location_for(BundleId(1)).reg());
    }

    TEST(JitRegisterAllocator, EvictsLowerWeightBundleAndRequeuesIt)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        AndSMIInstruction operation =
            builder.emplace_instruction<AndSMIInstruction>(
                entry, TaggedValueRef(parameter), TaggedValueRef(parameter));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(
            operation,
            std::vector<ProgramValueUseConstraint>{
                {0, AccessTiming::Late,
                 LocationRequirement::any_register(RegisterClass::GPR)},
                {1, AccessTiming::Late,
                 LocationRequirement::any_register(RegisterClass::GPR)}},
            ResultConstraint{AccessTiming::Late, fixed(x0)});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        ASSERT_GT(prepared.bundles()[0].allocation_priority,
                  prepared.bundles()[1].allocation_priority);
        ASSERT_LT(prepared.bundles()[0].spill_weight,
                  prepared.bundles()[1].spill_weight);

        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        EXPECT_EQ(x1, allocation.locations().location_for(BundleId(0)).reg());
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(1)).reg());
    }

    TEST(JitRegisterAllocator, FindsARegisterConflictBeforeTheInsertionPoint)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef long_lived =
            emplace_constant(builder, entry, Value::from_smi(1));
        TaggedValueRef later =
            emplace_constant(builder, entry, Value::from_smi(2));
        builder.emplace_instruction<AndSMIInstruction>(entry, later, later);
        for(size_t index = 0; index < 4; ++index)
        {
            builder.emplace_instruction<UninitializedInstruction>(entry);
        }
        builder.emplace_instruction<BareReturnInstruction>(entry, long_lived);
        ControlFlowGraph *graph = builder.finalize();

        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints = gpr_constraints(registers);
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_GT(prepared.bundles()[0].allocation_priority,
                  prepared.bundles()[1].allocation_priority);
        ASSERT_GT(prepared.bundles()[1].fragments[0].range.start,
                  prepared.bundles()[0].fragments[0].range.start);
        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        const BundleLocationAssignments &assignments = allocation.locations();

        EXPECT_EQ(x0, assignments.location_for(BundleId(0)).reg());
        EXPECT_EQ(x1, assignments.location_for(BundleId(1)).reg());
    }

    TEST(JitRegisterAllocator, RejectsRegisterPressureWithoutSplitting)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef lhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef rhs(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef result(
            builder.emplace_instruction<AndSMIInstruction>(entry, lhs, rhs));
        builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();

        constexpr std::array registers = {x0};
        AllocationConstraints constraints = gpr_constraints(registers);
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        ASSERT_EQ(prepared.bundles()[0].spill_weight,
                  prepared.bundles()[1].spill_weight);

        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result.has_error());
        EXPECT_EQ(RegisterAllocationError::RequiresSplittingOrSpilling,
                  assignment_result.error());
    }

    TEST(JitRegisterAllocator, SplitsBeforeFixedUseUnderRegisterPressure)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        AndSMIInstruction operation =
            builder.emplace_instruction<AndSMIInstruction>(
                entry, TaggedValueRef(parameter), TaggedValueRef(parameter));
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(operation));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(
            operation,
            std::vector<ProgramValueUseConstraint>{
                {0, AccessTiming::Late,
                 LocationRequirement::any_register(RegisterClass::GPR)},
                {1, AccessTiming::Late,
                 LocationRequirement::any_register(RegisterClass::GPR)}});
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        ASSERT_EQ(3u, allocation.bundles().size());
        EXPECT_EQ((LivenessRange{LivenessPosition(1), LivenessPosition(4)}),
                  allocation.bundles()[0].fragments[0].range);
        EXPECT_EQ((LivenessRange{LivenessPosition(3), LivenessPosition(4)}),
                  allocation.bundles()[1].fragments[0].range);
        EXPECT_EQ((LivenessRange{LivenessPosition(4), LivenessPosition(5)}),
                  allocation.bundles()[2].fragments[0].range);
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(0)).reg());
        EXPECT_EQ(x1, allocation.locations().location_for(BundleId(1)).reg());
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(2)).reg());
        ASSERT_EQ(1u, allocation.transfers().sets().size());
        const BundleTransferSet &set = allocation.transfers().sets().front();
        EXPECT_EQ(TransferPoint::before_instruction(return_instruction),
                  set.point);
        ASSERT_EQ(1u, set.transfers.size());
        EXPECT_EQ(BundleId(1), set.transfers[0].source);
        EXPECT_EQ(BundleId(2), set.transfers[0].destination);
    }

    TEST(JitRegisterAllocator, SplitsAfterFixedUseUnderRegisterPressure)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ConstInstruction fixed_definition =
            builder.emplace_instruction<ConstInstruction>(entry,
                                                          Value::from_smi(1));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(fixed_definition,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        ASSERT_EQ(3u, allocation.bundles().size());
        EXPECT_EQ((LivenessRange{LivenessPosition(1), LivenessPosition(2)}),
                  allocation.bundles()[0].fragments[0].range);
        EXPECT_EQ((LivenessRange{LivenessPosition(3), LivenessPosition(4)}),
                  allocation.bundles()[1].fragments[0].range);
        EXPECT_EQ((LivenessRange{LivenessPosition(2), LivenessPosition(5)}),
                  allocation.bundles()[2].fragments[0].range);
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(0)).reg());
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(1)).reg());
        EXPECT_EQ(x1, allocation.locations().location_for(BundleId(2)).reg());
        ASSERT_EQ(1u, allocation.transfers().sets().size());
        const BundleTransferSet &set = allocation.transfers().sets().front();
        EXPECT_EQ(TransferPoint::before_instruction(fixed_definition),
                  set.point);
        ASSERT_EQ(1u, set.transfers.size());
        EXPECT_EQ(BundleId(0), set.transfers[0].source);
        EXPECT_EQ(BundleId(2), set.transfers[0].destination);
    }

    TEST(JitRegisterAllocator, SplitsConflictingFixedRegisters)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x1)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        ASSERT_EQ(2u, allocation.bundles().size());
        EXPECT_EQ((LivenessRange{LivenessPosition(1), LivenessPosition(2)}),
                  allocation.bundles()[0].fragments[0].range);
        EXPECT_EQ((LivenessRange{LivenessPosition(2), LivenessPosition(3)}),
                  allocation.bundles()[1].fragments[0].range);
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(0)).reg());
        EXPECT_EQ(x1, allocation.locations().location_for(BundleId(1)).reg());
        ASSERT_EQ(1u, allocation.transfers().sets().size());
        const BundleTransferSet &set = allocation.transfers().sets().front();
        EXPECT_EQ(TransferPoint::before_instruction(return_instruction),
                  set.point);
        ASSERT_EQ(1u, set.transfers.size());
        EXPECT_EQ(BundleId(0), set.transfers[0].source);
        EXPECT_EQ(BundleId(1), set.transfers[0].destination);

        auto layout = AllocationFrameLayout::create(
            *graph, allocation.spill_slot_count());
        ASSERT_TRUE(layout);
        auto published =
            publish_allocation(prepared, allocation, layout.value());
        verify_published_allocation(*graph, prepared, allocation, constraints,
                                    published);
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  published.assignments().at(
                      regalloc::OccurrenceAnchor::result(parameter.id())));
        EXPECT_EQ(
            PhysicalLocation::reg(x1),
            published.assignments().at(regalloc::OccurrenceAnchor::operand(
                return_instruction.id(),
                BareReturnInstruction::return_value_operand_index)));
    }

    TEST(JitAllocationPublication, PreservesStackKindAcrossAliasingSplit)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        // Force a register fragment between the two fixed stack locations.
        auto op = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(parameter), TaggedValueRef(parameter));
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        auto *graph = builder.finalize();

        auto incoming =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 32});
        auto outgoing = PhysicalLocation::stack(
            {StackLocationKind::OutgoingCallArgument, 32});
        EXPECT_TRUE(incoming.aliases(outgoing));
        EXPECT_EQ(incoming, outgoing);
        EXPECT_FALSE(incoming.exactly_matches(outgoing));
        EXPECT_TRUE(incoming.exactly_matches(incoming));
        constexpr auto index =
            BareReturnInstruction::return_value_operand_index;
        auto constraints = gpr_constraints(
            default_gprs,
            {InstructionAllocationConstraints(
                 parameter, {},
                 ResultConstraint{AccessTiming::Late,
                                  LocationRequirement::fixed(incoming)}),
             InstructionAllocationConstraints(
                 ret, {{index, AccessTiming::Early,
                        LocationRequirement::fixed(outgoing)}})});
        auto problem = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(problem);
        auto allocation = assign_bundles(problem.value(), constraints);
        ASSERT_TRUE(allocation);
        auto layout = AllocationFrameLayout::create(
            *graph, allocation.value().spill_slot_count());
        ASSERT_TRUE(layout);
        auto published = publish_allocation(problem.value(), allocation.value(),
                                            layout.value());
        const auto &assignments = published.assignments();
        auto definition =
            assignments.at(regalloc::OccurrenceAnchor::result(parameter.id()));
        auto input = assignments.at(
            regalloc::OccurrenceAnchor::operand(ret.id(), index));
        ASSERT_TRUE(definition.is_stack());
        EXPECT_EQ(StackLocationKind::IncomingParameter,
                  definition.stack().kind());
        EXPECT_TRUE(
            assignments.at(regalloc::OccurrenceAnchor::operand(op.id(), 0))
                .is_register());
        ASSERT_TRUE(input.is_stack());
        EXPECT_EQ(32, input.stack().byte_offset());
        ASSERT_EQ(StackLocationKind::OutgoingCallArgument,
                  input.stack().kind());
        verify_published_allocation(*graph, problem.value(), allocation.value(),
                                    constraints, published);
    }

    TEST(JitRegisterAllocator,
         PreservesFixedStackLocationsForConstraintSplitting)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        LocationRequirement incoming =
            LocationRequirement::fixed(PhysicalLocation::stack(
                StackLocation(StackLocationKind::IncomingParameter, 32)));
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, incoming});
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_EQ(2u, prepared.fixed_constraints().size());
        PhysicalLocation entry_location =
            prepared.fixed_constraints()[0].location;
        ASSERT_TRUE(entry_location.is_stack());
        EXPECT_EQ(StackLocationKind::IncomingParameter,
                  entry_location.stack().kind());
        EXPECT_EQ(32, entry_location.stack().byte_offset());
        EXPECT_EQ(x0, prepared.fixed_constraints()[1].location.reg());

        std::string dump = format_prepared_allocation(prepared);
        EXPECT_NE(std::string::npos,
                  dump.find("fixed = incoming_parameter(32)"));
        EXPECT_NE(std::string::npos, dump.find("fixed = x0"));
        EXPECT_NE(std::string::npos,
                  dump.find("fixed = [o0:incoming_parameter(32), o1:x0]"));

        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        ASSERT_EQ(2u, allocation.bundles().size());
        PhysicalLocation stack =
            allocation.locations().physical_location_for(BundleId(0));
        ASSERT_TRUE(stack.is_stack());
        EXPECT_EQ(StackLocationKind::IncomingParameter, stack.stack().kind());
        EXPECT_EQ(32, stack.stack().byte_offset());
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(1)).reg());
        ASSERT_EQ(1u, allocation.transfers().sets().size());
        EXPECT_EQ(TransferPoint::before_instruction(return_instruction),
                  allocation.transfers().sets()[0].point);
    }

    TEST(JitRegisterAllocator,
         LocationIndependentSideExitUseStaysInFixedStackLocation)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);

        ParameterInstruction region_parameter =
            builder.make_instruction<ParameterInstruction>();
        std::array<ProgramValueRef, 1> captured = {
            ProgramValueRef(region_parameter)};
        ExitToInterpreterInstruction exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                captured, BytecodePCOffset{9});
        std::array<InstructionId, 1> region_parameters = {
            region_parameter.id()};
        std::array<InstructionId, 1> region_instructions = {exit.id()};
        SideExitRegionId region =
            builder
                .make_side_exit_region(region_parameters, region_instructions)
                ->id();
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(parameter)};
        ResumeInInterpreterWithSideExitInstruction owner =
            builder.emplace_instruction<
                ResumeInInterpreterWithSideExitInstruction>(entry, arguments,
                                                            region);
        ControlFlowGraph *graph = builder.finalize();

        LocationRequirement incoming =
            LocationRequirement::fixed(PhysicalLocation::stack(
                StackLocation(StackLocationKind::IncomingParameter, 32)));
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, incoming});
        overrides.emplace_back(
            owner,
            std::vector<ProgramValueUseConstraint>{
                {ResumeInInterpreterWithSideExitInstruction::
                     side_exit_arguments_operand_index,
                 AccessTiming::Late, LocationRequirement::any_location()}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        bool found_side_exit_use = false;
        for(const Occurrence &occurrence: prepared.occurrences())
        {
            if(occurrence.anchor.kind() !=
                   OccurrenceAnchor::Kind::InstructionOperand ||
               occurrence.anchor.instruction_id() != owner.id())
            {
                continue;
            }
            found_side_exit_use = true;
            EXPECT_FALSE(occurrence.register_required);
            EXPECT_EQ(0u, occurrence.spill_weight);
        }
        EXPECT_TRUE(found_side_exit_use);

        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        ASSERT_EQ(1u, allocation.bundles().size());
        PhysicalLocation location =
            allocation.locations().physical_location_for(BundleId(0));
        ASSERT_TRUE(location.is_stack());
        EXPECT_EQ(32, location.stack().byte_offset());
        EXPECT_TRUE(allocation.transfers().sets().empty());

        auto layout = AllocationFrameLayout::create(
            *graph, allocation.spill_slot_count());
        ASSERT_TRUE(layout);
        auto published =
            publish_allocation(prepared, allocation, layout.value());
        verify_published_allocation(*graph, prepared, allocation, constraints,
                                    published);
        auto input =
            published.assignments().at(regalloc::OccurrenceAnchor::operand(
                owner.id(), ResumeInInterpreterWithSideExitInstruction::
                                side_exit_arguments_operand_index));
        ASSERT_TRUE(input.is_stack());
        EXPECT_EQ(StackLocationKind::IncomingParameter, input.stack().kind());
        EXPECT_EQ(location, input);
    }

    TEST(JitRegisterAllocator, GroupsSamePointSplitTransfersInParallel)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        AndSMIInstruction operation =
            builder.emplace_instruction<AndSMIInstruction>(
                entry, TaggedValueRef(lhs), TaggedValueRef(rhs));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(operation));
        ControlFlowGraph *graph = builder.finalize();

        LocationRequirement lhs_stack =
            LocationRequirement::fixed(PhysicalLocation::stack(
                StackLocation(StackLocationKind::IncomingParameter, 32)));
        LocationRequirement rhs_stack =
            LocationRequirement::fixed(PhysicalLocation::stack(
                StackLocation(StackLocationKind::IncomingParameter, 24)));
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(lhs, std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, lhs_stack});
        overrides.emplace_back(rhs, std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, rhs_stack});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();

        ASSERT_EQ(1u, allocation.transfers().sets().size());
        const BundleTransferSet &set = allocation.transfers().sets().front();
        EXPECT_EQ(TransferPoint::before_instruction(operation), set.point);
        ASSERT_EQ(2u, set.transfers.size());
        EXPECT_EQ(BundleId(0), set.transfers[0].source);
        EXPECT_EQ(BundleId(3), set.transfers[0].destination);
        EXPECT_EQ(BundleId(1), set.transfers[1].source);
        EXPECT_EQ(BundleId(4), set.transfers[1].destination);

        EXPECT_EQ("allocation_result {\n"
                  "  b0 [[1, 2):l0] = incoming_parameter(32)\n"
                  "  b1 [[1, 2):l1] = incoming_parameter(24)\n"
                  "  b2 [[3, 5):l2] = x0\n"
                  "  b3 [[2, 3):l0] = x0\n"
                  "  b4 [[2, 3):l1] = x1\n"
                  "  transfers {\n"
                  "    before(%2) [b0 -> b3, b1 -> b4]\n"
                  "  }\n"
                  "}\n",
                  format_register_allocation(prepared, allocation));
    }

    TEST(JitRegisterAllocator, RejectsSameInstructionLocationConflict)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        AndSMIInstruction operation =
            builder.emplace_instruction<AndSMIInstruction>(
                entry, TaggedValueRef(parameter), TaggedValueRef(parameter));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(operation));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(operation,
                               std::vector<ProgramValueUseConstraint>{
                                   {0, AccessTiming::Early, fixed(x0)},
                                   {1, AccessTiming::Early, fixed(x1)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result.has_error());
        EXPECT_EQ(RegisterAllocationError::RequiresConstraintFixup,
                  assignment_result.error());
    }

    TEST(JitRegisterAllocator, AvoidsClobberedRegisters)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        std::span<const ProgramValueRef> captured;
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{7});
        builder.emplace_instruction<BareReturnInstruction>(entry, parameter);
        ControlFlowGraph *graph = builder.finalize();

        RegisterSet clobbers;
        clobbers.insert(x0);
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(
            snapshot, std::vector<ProgramValueUseConstraint>{}, std::nullopt,
            std::vector<TemporaryConstraint>{}, clobbers);
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        auto assignment_result = assign_bundles(prepared, constraints);
        ASSERT_TRUE(assignment_result);

        EXPECT_EQ(x1, assignment_result.value()
                          .locations()
                          .location_for(BundleId(0))
                          .reg());
    }

    TEST(JitAllocationPublication, PreservesPointIdentityAndStackClasses)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        auto value = emplace_constant(builder, entry, Value::from_smi(7));
        std::array<ProgramValueRef, 1> arguments = {value};
        BlockEdge *left = builder.make_block_edge(entry, exit, arguments);
        BlockEdge *right = builder.make_block_edge(entry, exit, arguments);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, value, left, right);
        auto parameter = builder.emplace_parameter<ParameterInstruction>(exit);
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            exit, TaggedValueRef(parameter));
        auto *graph = builder.finalize();

        auto missing = AllocationFrameLayout::create(*graph, 1);
        ASSERT_FALSE(missing);
        EXPECT_EQ(RegisterAllocationError::MissingBytecodeStateOrder,
                  missing.error());
        auto layout = AllocationFrameLayout::create(*graph, 0);
        ASSERT_TRUE(layout);
        const auto incoming =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 64});
        const auto local =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -8});
        const auto reg = PhysicalLocation::reg(v0);
        auto published = [&] {
            PreparedAllocationProblem problem({}, {}, {}, {}, {}, {}, {}, {});
            BundleTransferSchedule native;
            auto add = [&](TransferPoint point, uint32_t src, uint32_t dst) {
                native.add(point, {BundleId(src), BundleId(dst)});
            };
            add(TransferPoint::block_entry(entry), 0, 1);
            add(TransferPoint::before_instruction(branch), 1, 2);
            add(TransferPoint::block_exit(entry), 2, 1);
            add(TransferPoint::block_edge(left), 1, 2);
            add(TransferPoint::block_edge(right), 0, 2);
            RegisterAllocationResult allocation(
                std::vector<LiveBundle>(
                    3, LiveBundle{RegisterClass::SIMD, {}, {}, 0, 0}),
                BundleLocationAssignments({ProgramLocation::physical(incoming),
                                           ProgramLocation::physical(local),
                                           ProgramLocation::physical(reg)}),
                std::move(native), {}, 0);
            auto result =
                publish_allocation(problem, allocation, layout.value());
            verify_published_allocation(*graph, problem, allocation,
                                        gpr_constraints(default_gprs), result);
            return result;
        }();

        auto check = [](TransferSequence sequence, PhysicalLocation source,
                        PhysicalLocation destination) {
            ASSERT_EQ(1u, sequence.size());
            ASSERT_EQ(1u, sequence.front().get().size());
            EXPECT_EQ((Transfer{AllocationType::SIMD64, source, destination}),
                      sequence.front().get().front());
        };
        const auto &schedule = published.transfers();
        auto start = schedule.entry(entry->id());
        check(schedule.before(branch.id()), local, reg);
        check(schedule.exit(entry->id()), reg, local);
        check(schedule.edge(left->id()), local, reg);
        check(schedule.edge(right->id()), incoming, reg);
        check(start, incoming, local);
        ASSERT_FALSE(start.empty());
        ASSERT_FALSE(start.front().get().empty());
        EXPECT_EQ(StackLocationKind::IncomingParameter,
                  start.front().get().front().source.stack().kind());
        EXPECT_EQ(&start.front().get(),
                  &schedule.entry(entry->id()).front().get());
        EXPECT_TRUE(schedule.entry(exit->id()).empty());
        EXPECT_TRUE(schedule.before(ret.id()).empty());
        EXPECT_TRUE(schedule.exit(exit->id()).empty());
    }

    TEST(JitAllocationPublication, ChecksEachParallelPhaseBeforeComposition)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *block = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(block);
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            block, TaggedValueRef(parameter));
        auto *graph = builder.finalize();
        auto entry = TransferPoint::block_entry(block);
        auto before = TransferPoint::before_instruction(ret);
        auto x = PhysicalLocation::reg(x0);
        auto y = PhysicalLocation::reg(x1);
        auto v = PhysicalLocation::reg(v0);
        auto local =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -8});
        auto spill =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -8});
        constexpr auto gpr = AllocationType::GPR64Raw;
        constexpr auto simd = AllocationType::SIMD64;
        auto scratch =
            gpr_constraints(default_gprs).target().materialization_scratch();

        // Identities and overwrites in successive phases are legal.
        verify_transfers(*graph, {{entry, {gpr, x, local}},
                                  {before, {gpr, y, spill}},
                                  {before, {gpr, x, x}}});
        EXPECT_DEATH(verify_transfers(*graph, {{before, {gpr, x, local}},
                                               {before, {gpr, y, spill}}}),
                     "duplicate JIT transfer destination");
        EXPECT_DEATH(verify_transfers(*graph, {{before, {gpr, x, y}},
                                               {before, {gpr, x, y}}}),
                     "duplicate JIT transfer destination");
        EXPECT_DEATH(verify_transfers(*graph, {{before, {gpr, v, x}}}),
                     "register class mismatch");
        EXPECT_DEATH(verify_transfers(*graph, {{before, {gpr, x, v}}}),
                     "register class mismatch");
        EXPECT_DEATH(
            verify_transfers(
                *graph,
                {{before, {gpr, PhysicalLocation::reg(scratch.gpr.saved), x}}}),
            "reserved scratch register");
        EXPECT_DEATH(
            verify_transfers(
                *graph,
                {{before,
                  {simd, v, PhysicalLocation::reg(scratch.simd.temporary)}}}),
            "reserved scratch register");
        // In one phase the SIMD read sees the slot before the GPR write.
        verify_transfers(
            *graph, {{before, {gpr, x, local}}, {before, {simd, spill, v}}});
        // The terminator is the first instruction, so entry and before combine.
        EXPECT_DEATH(verify_transfers(*graph, {{entry, {gpr, x, local}},
                                               {before, {simd, spill, v}}}),
                     "inconsistent JIT transfer read type");
    }

    TEST(JitAllocationPublication,
         StackClassesResetAtInstructionsAndBetweenArms)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        auto value = emplace_constant(builder, entry, Value::from_smi(1));
        std::array<ProgramValueRef, 1> arguments = {value};
        auto *left = builder.make_block_edge(entry, target, arguments);
        auto *right = builder.make_block_edge(entry, target, arguments);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, value, left, right);
        auto parameter =
            builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(parameter));
        auto *graph = builder.finalize();

        auto start = TransferPoint::block_entry(entry);
        auto first = TransferPoint::before_instruction(value.instruction_id());
        auto before = TransferPoint::before_instruction(branch);
        auto exit = TransferPoint::block_exit(entry);
        auto a = TransferPoint::block_edge(left);
        auto b = TransferPoint::block_edge(right);
        auto slot =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -8});
        Transfer store{AllocationType::GPR64Raw, PhysicalLocation::reg(x0),
                       slot};
        Transfer load{AllocationType::SIMD64, slot, PhysicalLocation::reg(v0)};
        Transfer other{AllocationType::GPR64Raw, PhysicalLocation::reg(x1),
                       PhysicalLocation::stack(
                           {StackLocationKind::LocalOrTemporary, -16})};

        verify_transfers(*graph,
                         {{start, store}, {before, load}, {exit, store}});
        verify_transfers(*graph, {{exit, other}, {a, store}, {b, load}});
        EXPECT_DEATH(verify_transfers(*graph, {{start, store}, {first, load}}),
                     "inconsistent JIT transfer read type");
        EXPECT_DEATH(verify_transfers(*graph, {{exit, store}, {a, load}}),
                     "inconsistent JIT transfer read type");
        EXPECT_DEATH(verify_transfers(*graph, {{exit, store}, {b, load}}),
                     "inconsistent JIT transfer read type");
    }

    TEST(JitAllocationPublication, RejectsOrphanedAndChangedTransfers)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        auto *graph = builder.finalize();
        auto constraints = gpr_constraints(default_gprs);
        auto layout = AllocationFrameLayout::create(*graph, 0);
        ASSERT_TRUE(layout);
        PreparedAllocationProblem problem({}, {}, {}, {}, {}, {}, {}, {});
        auto native = [](std::optional<TransferPoint> point,
                         StackLocationKind kind =
                             StackLocationKind::IncomingParameter) {
            BundleTransferSchedule transfers;
            if(point)
            {
                transfers.add(*point, {BundleId(0), BundleId(1)});
            }
            return RegisterAllocationResult(
                std::vector<LiveBundle>(
                    2, LiveBundle{RegisterClass::GPR, {}, {}, 0, 0}),
                BundleLocationAssignments(
                    {ProgramLocation::physical(
                         PhysicalLocation::stack({kind, 32})),
                     ProgramLocation::physical(PhysicalLocation::reg(x0))}),
                std::move(transfers), {}, 0);
        };
        auto verify = [&](const RegisterAllocationResult &expected,
                          const RegisterAllocationResult &actual) {
            auto published =
                publish_allocation(problem, actual, layout.value());
            verify_published_allocation(*graph, problem, expected, constraints,
                                        published);
        };
        auto point = TransferPoint::before_instruction(ret);
        auto regular = native(point);
        auto empty = native(std::nullopt);
        verify(regular, regular);
        EXPECT_DEATH(verify(regular, empty),
                     "incorrect published JIT transfer phase");
        EXPECT_DEATH(verify(empty, regular),
                     "unexpected published JIT transfer phase");
        // The same offset aliases for transfer composition, but changing
        // the stack kind is still a publication error.
        auto wrong_kind =
            native(point, StackLocationKind::OutgoingCallArgument);
        EXPECT_DEATH(verify(regular, wrong_kind),
                     "incorrect published JIT transfer phase");
        auto terminal_exit = native(TransferPoint::block_exit(entry));
        EXPECT_DEATH(verify(terminal_exit, terminal_exit),
                     "orphaned JIT transfer point");
        auto missing =
            native(TransferPoint::before_instruction(InstructionId(9999)));
        EXPECT_DEATH(verify(empty, missing), "orphaned JIT transfer point");
        EXPECT_DEATH(verify(missing, empty), "orphaned JIT transfer point");
    }

    TEST(JitAllocationIntegration, LoadsBothPointerArgumentsBeforeReturn)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto fp = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        auto pc = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        auto ret = builder.emplace_instruction<ReturnInstruction>(
            entry, TaggedValueRef(value), PointerRef(fp), TaggedValueRef(value),
            PointerRef(pc));
        ControlFlowGraph *graph = builder.finalize();

        constexpr StackLocation fp_slot(StackLocationKind::IncomingParameter,
                                        32);
        constexpr StackLocation pc_slot(StackLocationKind::IncomingParameter,
                                        40);
        auto from_stack = [](Instruction parameter, StackLocation slot) {
            return InstructionAllocationConstraints(
                parameter, {},
                ResultConstraint{
                    AccessTiming::Late,
                    LocationRequirement::fixed(PhysicalLocation::stack(slot))});
        };
        AllocationConstraints constraints = gpr_constraints(
            default_gprs,
            {fixed_result(value, x0), from_stack(fp, fp_slot),
             from_stack(pc, pc_slot),
             InstructionAllocationConstraints(
                 ret, {{ReturnInstruction::previous_frame_pointer_operand_index,
                        AccessTiming::Early, fixed(x1)},
                       {ReturnInstruction::return_pc_operand_index,
                        AccessTiming::Early, fixed(x2)}})});
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const Block *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(3u, rebuilt->instructions().size());
        EXPECT_EQ(ret.id(), rebuilt->instruction_at(2).id());
        const auto &assignments = output.assignments;
        EXPECT_EQ(
            PhysicalLocation::reg(x1),
            assignments.input(
                ret, ReturnInstruction::previous_frame_pointer_operand_index));
        EXPECT_EQ(
            PhysicalLocation::reg(x2),
            assignments.input(ret, ReturnInstruction::return_pc_operand_index));
        bool loaded_fp = false;
        bool loaded_pc = false;
        for(size_t i = 0; i < 2; ++i)
        {
            Instruction instruction = rebuilt->instruction_at(i);
            ASSERT_EQ(InstructionKind::RegisterLoadStack, instruction.kind());
            RegisterLoadStackInstruction load =
                instruction.as<RegisterLoadStackInstruction>();
            EXPECT_EQ(StackLocationKind::IncomingParameter,
                      load.source().kind());
            loaded_fp |= load.source().byte_offset() == fp_slot.byte_offset() &&
                         load.destination() == x1;
            loaded_pc |= load.source().byte_offset() == pc_slot.byte_offset() &&
                         load.destination() == x2;
        }
        EXPECT_TRUE(loaded_fp);
        EXPECT_TRUE(loaded_pc);
    }

    TEST(JitAllocationIntegration,
         DuplicateEdgeArgumentMovesOnceAndPreservesSource)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto *target = builder.emplace_block();
        auto mid = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{ProgramValueRef(mid), ProgramValueRef(mid)};
        auto *edge = builder.make_block_edge(entry, target, args);
        auto jump = builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, edge);
        auto bound = builder.emplace_parameter<ParameterInstruction>(target);
        auto retained = builder.emplace_parameter<ParameterInstruction>(target);
        auto use = builder.emplace_instruction<AndSMIInstruction>(
            target, TaggedValueRef(bound), TaggedValueRef(retained));
        builder.emplace_instruction<BareReturnInstruction>(target,
                                                           TaggedValueRef(use));
        auto *graph = builder.finalize();

        // The bisect._right failure: hi = mid while mid itself stays live.
        constexpr PhysicalRegister x6(RegisterClass::GPR, 6);
        constexpr PhysicalRegister x13(RegisterClass::GPR, 13);
        constexpr std::array registers{x6, x13};
        auto constraints = gpr_constraints(
            registers, {fixed_result(mid, x6), fixed_result(bound, x13),
                        fixed_result(retained, x6)});
        auto result = allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        const auto &locations = output.assignments;
        EXPECT_EQ(PhysicalLocation::reg(x6), locations.result(mid.id()));
        EXPECT_EQ(PhysicalLocation::reg(x13), locations.result(bound.id()));
        EXPECT_EQ(PhysicalLocation::reg(x6), locations.result(retained.id()));
        EXPECT_EQ(PhysicalLocation::reg(x13), locations.input(use, 0));
        EXPECT_EQ(PhysicalLocation::reg(x6), locations.input(use, 1));
        ASSERT_EQ(2u, edge->arguments().size());
        EXPECT_EQ(mid.id(), edge->arguments()[0].instruction_id());
        EXPECT_EQ(mid.id(), edge->arguments()[1].instruction_id());

        const auto &blocks = output.graph->blocks();
        ASSERT_EQ(3u, blocks.size());
        ASSERT_EQ(1u, blocks[0]->instruction_ids().size());
        EXPECT_EQ(jump.id(), output.assignments.original_id(
                                 blocks[0]->instruction_ids().front()));
        ASSERT_EQ(1u, blocks[0]->block_successor_edges().size());
        auto *incoming = blocks[0]->block_successor_edges()[0];
        EXPECT_EQ(edge->arguments(), incoming->arguments());
        auto *helper = incoming->target();
        ASSERT_EQ(blocks[2], helper);
        EXPECT_TRUE(helper->parameter_ids().empty());
        ASSERT_EQ(2u, helper->instruction_ids().size());
        expect_register_move(helper->instruction_at(0), x13, x6);
        ASSERT_EQ(1u, helper->block_successor_edges().size());
        auto *outgoing = helper->block_successor_edges()[0];
        EXPECT_TRUE(outgoing->arguments().empty());
        EXPECT_EQ(blocks[1], outgoing->target());
        EXPECT_EQ(target->parameter_ids(), blocks[1]->parameter_ids());
        ASSERT_FALSE(blocks[1]->instruction_ids().empty());
        EXPECT_EQ(use.id(), blocks[1]->instruction_ids().front());
    }

    TEST(JitAllocationIntegration,
         HandAssignedLocationsFollowOperandDefinitions)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Machine);
        auto *entry = builder.emplace_block();
        auto left = builder.emplace_parameter<ParameterInstruction>(entry);
        auto right = builder.emplace_parameter<ParameterInstruction>(entry);
        auto op = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(left), TaggedValueRef(right));
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(op));
        const auto *graph = builder.finalize();

        HandAssignedLocations locations;
        locations.assign_result(left.id(), PhysicalLocation::reg(x0));
        locations.assign_result(right.id(), PhysicalLocation::reg(x1));
        locations.assign_result(op.id(), PhysicalLocation::reg(x2));
        locations.assign_temporary(op.id(), 0, PhysicalLocation::reg(x1));
        const PhysicalLocation spill =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -8});
        locations.assign_input(op, 0, spill);
        const EffectiveAssignments assignments =
            std::move(locations).finish(*graph);
        EXPECT_EQ(spill, assignments.input(op, 0));
        EXPECT_EQ(PhysicalLocation::reg(x0), assignments.result(left.id()));
        EXPECT_EQ(PhysicalLocation::reg(x1), assignments.input(op, 1));
        EXPECT_EQ(PhysicalLocation::reg(x2), assignments.result(op.id()));
        EXPECT_EQ(PhysicalLocation::reg(x1), assignments.temporary(op.id(), 0));
    }

    TEST(JitAllocationIntegration, RebuiltBranchUsesOriginalOperandAndTemporary)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto *target = builder.emplace_block();
        auto condition = builder.emplace_parameter<ParameterInstruction>(entry);
        auto *yes = builder.make_block_edge(entry, target);
        auto *no = builder.make_block_edge(entry, target);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition), yes, no);
        auto value = emplace_constant(builder, target, Value::from_smi(1));
        builder.emplace_instruction<BareReturnInstruction>(target, value);
        auto *graph = builder.finalize();

        constexpr auto index =
            ConditionalBranchInstruction::condition_operand_index;
        auto constraints = gpr_constraints(
            default_gprs,
            {fixed_result(condition, x0),
             InstructionAllocationConstraints(
                 branch, {{index, AccessTiming::Early, fixed(x1)}},
                 std::nullopt, {TemporaryConstraint(fixed(x2))})});
        auto result = allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        auto *block = output.graph->normal_entry_block();
        auto rebuilt =
            block->instruction_at(block->instruction_ids().size() - 1);
        ASSERT_EQ(InstructionKind::ConditionalBranch, rebuilt.kind());
        ASSERT_NE(branch.id(), rebuilt.id());
        const auto &assignments = output.assignments;
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  assignments.result(condition.id()));
        EXPECT_EQ(PhysicalLocation::reg(x1), assignments.input(rebuilt, index));
        EXPECT_EQ(PhysicalLocation::reg(x2),
                  assignments.temporary(rebuilt.id(), 0));
    }

    TEST(JitAllocationIntegration, OnlyOneArmNeedsACopyToSharedTarget)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto *target = builder.emplace_block();
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array yes_args{ProgramValueRef(a)};
        std::array no_args{ProgramValueRef(b)};
        auto *yes = builder.make_block_edge(entry, target, yes_args);
        auto *no = builder.make_block_edge(entry, target, no_args);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(a), yes, no);
        auto param = builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(param));
        auto *graph = builder.finalize();
        auto constraints = gpr_constraints(
            default_gprs, {fixed_result(a, x0), fixed_result(b, x1),
                           fixed_result(param, x0)});
        auto result = allocate_registers(*graph, constraints);
        ASSERT_TRUE(result);
        auto &published = result.value();
        auto output =
            materialize_cfg(session, *graph, published.transfers(),
                            constraints.target().materialization_scratch());
        EXPECT_TRUE(published.transfers().edge(yes->id()).empty());
        EXPECT_FALSE(published.transfers().edge(no->id()).empty());
        const auto &blocks = output.graph->blocks();
        ASSERT_EQ(3u, blocks.size());
        ASSERT_EQ(1u, blocks[0]->instruction_ids().size());
        ASSERT_EQ(InstructionKind::ConditionalBranch,
                  blocks[0]->instruction_at(0).kind());
        auto rebuilt =
            blocks[0]->instruction_at(0).as<ConditionalBranchInstruction>();
        EXPECT_NE(branch.id(), rebuilt.id());
        EXPECT_EQ(branch.id(), output.overlay.original_id(rebuilt.id()));
        EXPECT_EQ(a.id(), rebuilt.condition().instruction_id());
        const EffectiveAssignments assignments(
            std::move(published).take_occurrences(), std::move(output.overlay));
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  assignments.input(
                      rebuilt,
                      ConditionalBranchInstruction::condition_operand_index));
        EXPECT_EQ(yes->arguments(), rebuilt.true_edge()->arguments());
        EXPECT_EQ(no->arguments(), rebuilt.false_edge()->arguments());
        EXPECT_EQ(blocks[1], rebuilt.true_edge()->target());
        EXPECT_EQ(blocks[2], rebuilt.false_edge()->target());
        ASSERT_EQ(2u, blocks[2]->instruction_ids().size());
        expect_register_move(blocks[2]->instruction_at(0), x0, x1);
        ASSERT_EQ(1u, blocks[2]->block_successor_edges().size());
        EXPECT_EQ(blocks[1], blocks[2]->block_successor_edges()[0]->target());
    }

    TEST(JitAllocationIntegration,
         RoutesSwappedLoopParametersBackToRebuiltBlock)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *loop = builder.emplace_block();
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        auto left = builder.emplace_parameter<ParameterInstruction>(loop);
        auto right = builder.emplace_parameter<ParameterInstruction>(loop);
        std::array initial{ProgramValueRef(a), ProgramValueRef(b)};
        std::array swapped{ProgramValueRef(right), ProgramValueRef(left)};
        BlockEdge *start = builder.make_block_edge(entry, loop, initial);
        BlockEdge *back = builder.make_block_edge(loop, loop, swapped);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    start);
        builder.emplace_instruction<UnconditionalBranchInstruction>(loop, back);
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints = gpr_constraints(
            default_gprs, {fixed_result(a, x0), fixed_result(b, x1),
                           fixed_result(left, x0), fixed_result(right, x1)});
        auto result = allocate_registers(*graph, constraints);
        ASSERT_TRUE(result);
        auto &published = result.value();
        auto output =
            materialize_cfg(session, *graph, published.transfers(),
                            constraints.target().materialization_scratch());
        EXPECT_TRUE(published.transfers().edge(start->id()).empty());
        ASSERT_FALSE(published.transfers().edge(back->id()).empty());
        const auto &blocks = output.graph->blocks();
        ASSERT_EQ(3u, blocks.size());
        const Block *rebuilt = blocks[1];
        const Block *helper = blocks[2];
        ASSERT_EQ(1u, rebuilt->block_successor_edges().size());
        EXPECT_EQ(helper, rebuilt->block_successor_edges()[0]->target());
        EXPECT_EQ(back->arguments(),
                  rebuilt->block_successor_edges()[0]->arguments());
        ASSERT_EQ(1u, helper->block_successor_edges().size());
        EXPECT_EQ(rebuilt, helper->block_successor_edges()[0]->target());
        EXPECT_EQ(4u, helper->instructions().size());
    }

    TEST(JitAllocationIntegration, EmptyScheduleReusesInstructionsInFreshGraph)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto value = emplace_constant(builder, entry, Value::from_smi(7));
        builder.emplace_instruction<BareReturnInstruction>(entry, value);
        auto *graph = builder.finalize();
        const auto constraints = gpr_constraints(default_gprs);
        auto result = allocate_registers(*graph, constraints);
        ASSERT_TRUE(result);
        auto &published = result.value();
        auto output =
            materialize_cfg(session, *graph, published.transfers(),
                            constraints.target().materialization_scratch());
        EXPECT_EQ(0u, published.transfers().point_count());
        EXPECT_NE(graph, output.graph);
        EXPECT_EQ(IRLevel::MachineSSA, graph->ir_level());
        EXPECT_EQ(IRLevel::Machine, output.graph->ir_level());
        ASSERT_EQ(1u, output.graph->blocks().size());
        auto *rebuilt = output.graph->normal_entry_block();
        EXPECT_NE(entry, rebuilt);
        EXPECT_EQ(entry->instruction_ids(), rebuilt->instruction_ids());
    }

    TEST(JitAllocationIntegration, SameRecoveryArgumentMovesBetweenExitOwners)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto captured = builder.make_instruction<ParameterInstruction>();
        std::array values{ProgramValueRef(captured)};
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            values, BytecodePCOffset{9});
        std::array params{captured.id()};
        std::array body{exit.id()};
        auto region = builder.make_side_exit_region(params, body)->id();
        std::array args{ProgramValueRef(value)};
        auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(value), args, TaggedValueClass::smi(),
                region);
        auto resume = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(entry, args, region);
        auto *graph = builder.finalize();
        auto constraints = gpr_constraints(
            default_gprs,
            {fixed_result(value, x0),
             InstructionAllocationConstraints(
                 guard, {{guard.side_exit_arguments_operand_index,
                          AccessTiming::Late, fixed(x0)}}),
             InstructionAllocationConstraints(
                 resume, {{resume.side_exit_arguments_operand_index,
                           AccessTiming::Late, fixed(x1)}})});
        auto result = allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        const auto &assignments = output.assignments;
        auto table =
            build_aarch64_side_exit_bindings(*output.graph, assignments);
        ASSERT_EQ(2u, table.bindings().size());
        EXPECT_EQ(
            (SideExitBinding{region, {TransitionLocation::register_file(0)}}),
            table[table.binding_for(guard.id())]);
        EXPECT_EQ(
            (SideExitBinding{region, {TransitionLocation::register_file(1)}}),
            table[table.binding_for(resume.id())]);
    }

    TEST(JitAllocationPublication, ForwardedDefinitionAcrossTwoSplits)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        auto captured = builder.make_instruction<ParameterInstruction>();
        std::array<ProgramValueRef, 1> values = {ProgramValueRef(captured)};
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            values, BytecodePCOffset{9});
        std::array<InstructionId, 1> params = {captured.id()};
        std::array<InstructionId, 1> body = {exit.id()};
        auto region = builder.make_side_exit_region(params, body)->id();
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(parameter)};
        auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(parameter), arguments,
                TaggedValueClass::smi(), region);
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(guard));
        auto *graph = builder.finalize();

        auto constraints = gpr_constraints(
            default_gprs, {InstructionAllocationConstraints(
                               parameter, {},
                               ResultConstraint{AccessTiming::Late, fixed(x0)}),
                           InstructionAllocationConstraints(
                               guard, {{0, AccessTiming::Early, fixed(x1)}}),
                           InstructionAllocationConstraints(
                               ret, {{0, AccessTiming::Early, fixed(x0)}})});
        auto result = allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        const auto &assignments = output.assignments;
        ASSERT_EQ(PhysicalLocation::reg(x0),
                  assignments.result(parameter.id()));
        ASSERT_EQ(PhysicalLocation::reg(x1), assignments.result(guard.id()));
        EXPECT_EQ(PhysicalLocation::reg(x0), assignments.input(ret, 0));

        auto *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(4u, rebuilt->instruction_ids().size());
        expect_register_move(rebuilt->instruction_at(0), x1, x0);
        EXPECT_EQ(guard.id(), rebuilt->instruction_ids()[1]);
        expect_register_move(rebuilt->instruction_at(2), x0, x1);
        EXPECT_EQ(ret.id(), rebuilt->instruction_ids()[3]);
        EXPECT_EQ(guard.id(), ret.return_value().instruction_id());
    }

    TEST(JitAllocationPublication, RepeatedInputHasDistinctFixedRegisters)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        auto op = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(parameter), TaggedValueRef(parameter));
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(op));
        auto *graph = builder.finalize();

        RegisterSet clobbers;
        clobbers.insert(x0);
        clobbers.insert(x1);
        auto constraints = gpr_constraints(
            default_gprs, {InstructionAllocationConstraints(
                               parameter, {},
                               ResultConstraint{AccessTiming::Late, fixed(x2)}),
                           InstructionAllocationConstraints(
                               op,
                               {{0, AccessTiming::Early,
                                 LocationRequirement::fixed_operand_copy(x0)},
                                {1, AccessTiming::Early,
                                 LocationRequirement::fixed_operand_copy(x1)}},
                               std::nullopt, {}, clobbers)});
        auto problem = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(problem);
        auto allocation = assign_bundles(problem.value(), constraints);
        ASSERT_TRUE(allocation);
        auto layout = AllocationFrameLayout::create(
            *graph, allocation.value().spill_slot_count());
        ASSERT_TRUE(layout);
        auto published = publish_allocation(problem.value(), allocation.value(),
                                            layout.value());
        verify_published_allocation(*graph, problem.value(), allocation.value(),
                                    constraints, published);
        const auto &assignments = published.assignments();
        EXPECT_EQ(
            PhysicalLocation::reg(x2),
            assignments.at(regalloc::OccurrenceAnchor::result(parameter.id())));
        EXPECT_EQ(
            PhysicalLocation::reg(x0),
            assignments.at(regalloc::OccurrenceAnchor::operand(op.id(), 0)));
        EXPECT_EQ(
            PhysicalLocation::reg(x1),
            assignments.at(regalloc::OccurrenceAnchor::operand(op.id(), 1)));

        auto unconstrained =
            gpr_constraints(default_gprs, {fixed_result(parameter, x2)});
        EXPECT_DEATH(verify_published_allocation(*graph, problem.value(),
                                                 allocation.value(),
                                                 unconstrained, published),
                     "unexpected JIT fixed operand copy request");

        // Swapping the two fixed copies leaves both covering bundles intact.
        auto swapped = gpr_constraints(
            default_gprs, {InstructionAllocationConstraints(
                               parameter, {},
                               ResultConstraint{AccessTiming::Late, fixed(x2)}),
                           InstructionAllocationConstraints(
                               op,
                               {{0, AccessTiming::Early,
                                 LocationRequirement::fixed_operand_copy(x1)},
                                {1, AccessTiming::Early,
                                 LocationRequirement::fixed_operand_copy(x0)}},
                               std::nullopt, {}, clobbers)});
        EXPECT_DEATH(verify_published_allocation(*graph, problem.value(),
                                                 allocation.value(), swapped,
                                                 published),
                     "incorrect JIT fixed operand copy destination");

        auto swapped_problem = prepare_register_allocation(*graph, swapped);
        ASSERT_TRUE(swapped_problem);
        auto swapped_allocation =
            assign_bundles(swapped_problem.value(), swapped);
        ASSERT_TRUE(swapped_allocation);
        auto swapped_publication =
            publish_allocation(swapped_problem.value(),
                               swapped_allocation.value(), layout.value());
        EXPECT_DEATH(verify_published_allocation(
                         *graph, problem.value(), allocation.value(),
                         constraints, swapped_publication),
                     "incorrect published JIT input location");
    }

    TEST(JitAllocationPublication, RequiresExactlyOneFixedIdentityCopy)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array arguments{TaggedValueRef(parameter)};
        auto call = builder.emplace_instruction<TrustedHandlerCallInstruction>(
            entry, arguments, allocator_test_trusted_target());
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        auto *graph = builder.finalize();
        auto constraints =
            gpr_constraints(default_gprs, {fixed_result(parameter, x1),
                                           trusted_call_constraints(call)});
        auto prepared = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared);
        const auto &original = prepared.value();
        ASSERT_EQ(1u, original.fixed_operand_copies().size());
        auto request = original.fixed_operand_copies().front();

        // Carry each altered request list through assignment and publication.
        // The effective register is x1 even when the request is missing.
        auto verify = [&](std::vector<FixedOperandCopyConstraint> requests) {
            PreparedAllocationProblem problem(
                original.block_ranges(), original.occurrences(),
                original.fixed_constraints(), std::move(requests),
                original.live_ranges(), original.bundles(), original.clobbers(),
                original.bundle_affinities());
            auto allocation = assign_bundles(problem, constraints);
            ASSERT_TRUE(allocation);
            auto layout = AllocationFrameLayout::create(
                *graph, allocation.value().spill_slot_count());
            ASSERT_TRUE(layout);
            auto published =
                publish_allocation(problem, allocation.value(), layout.value());
            ASSERT_EQ(
                PhysicalLocation::reg(x1),
                published.assignments().at(regalloc::OccurrenceAnchor::operand(
                    call.id(),
                    TrustedHandlerCallInstruction::arguments_operand_index)));
            verify_published_allocation(*graph, problem, allocation.value(),
                                        constraints, published);
            auto phases = published.transfers().before(call.id());
            ASSERT_EQ(1u, phases.size());
            ASSERT_EQ(1u, phases.front().get().size());
            EXPECT_EQ(
                (Transfer{AllocationType::GPR64Raw, PhysicalLocation::reg(x1),
                          PhysicalLocation::reg(x1)}),
                phases.front().get().front());
            EXPECT_TRUE(materializer::compose_transfers(phases).empty());
        };
        verify({request});
        EXPECT_DEATH(verify({}), "missing JIT fixed operand copy request");
        EXPECT_DEATH(verify({request, request}),
                     "duplicate JIT fixed operand copy request");
    }

    TEST(JitAllocationPublication, FixedCopyWithoutRegularTransfers)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<TaggedValueRef, 1> arguments = {TaggedValueRef(parameter)};
        auto call = builder.emplace_instruction<TrustedHandlerCallInstruction>(
            entry, arguments, allocator_test_trusted_target());
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        auto *graph = builder.finalize();

        auto constraints = gpr_constraints(
            default_gprs, {InstructionAllocationConstraints(
                               parameter, {},
                               ResultConstraint{AccessTiming::Late, fixed(x2)}),
                           trusted_call_constraints(call),
                           InstructionAllocationConstraints(
                               ret, {{0, AccessTiming::Early, fixed(x0)}})});
        std::optional<PublishedAllocation> published;
        {
            auto problem = prepare_register_allocation(*graph, constraints);
            ASSERT_TRUE(problem);
            auto allocation = assign_bundles(problem.value(), constraints);
            ASSERT_TRUE(allocation);
            auto layout = AllocationFrameLayout::create(
                *graph, allocation.value().spill_slot_count());
            ASSERT_TRUE(layout);
            published.emplace(publish_allocation(
                problem.value(), allocation.value(), layout.value()));
            verify_published_allocation(*graph, problem.value(),
                                        allocation.value(), constraints,
                                        *published);
        }
        const auto &assignments = published->assignments();
        EXPECT_EQ(0u, published->managed_frame_spill_extent());
        EXPECT_EQ(
            PhysicalLocation::reg(x2),
            assignments.at(regalloc::OccurrenceAnchor::result(parameter.id())));
        EXPECT_EQ(PhysicalLocation::reg(x1),
                  assignments.at(regalloc::OccurrenceAnchor::operand(
                      call.id(),
                      TrustedHandlerCallInstruction::arguments_operand_index)));
        EXPECT_EQ(
            PhysicalLocation::reg(x0),
            assignments.at(regalloc::OccurrenceAnchor::result(call.id())));
        EXPECT_EQ(
            PhysicalLocation::reg(x0),
            assignments.at(regalloc::OccurrenceAnchor::operand(
                ret.id(), BareReturnInstruction::return_value_operand_index)));
        auto phases = published->transfers().before(call.id());
        ASSERT_EQ(1u, phases.size());
        ASSERT_EQ(1u, phases[0].get().size());
        EXPECT_EQ((Transfer{AllocationType::GPR64Raw, PhysicalLocation::reg(x2),
                            PhysicalLocation::reg(x1)}),
                  phases[0].get()[0]);
    }

    TEST(JitRegisterAllocator, SpillsFixedOperandCopyCarrierAcrossTrustedCall)
    {
        test::VmTestContext context;
        CodeObject *code = context.compile_file(L"pass");
        code->n_locals = 2;
        code->n_temporaries = 1;
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<TaggedValueRef, 1> arguments = {TaggedValueRef(parameter)};
        TrustedHandlerCallInstruction call =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, arguments, allocator_test_trusted_target());
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.push_back(trusted_call_constraints(call));
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        if(!assignment_result)
        {
            FAIL() << "allocation failed with error "
                   << static_cast<int>(assignment_result.error()) << "\n"
                   << format_prepared_allocation(prepared);
        }
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        EXPECT_EQ(1u, allocation.spill_slot_count());
        ASSERT_EQ(4u, allocation.bundles().size());
        EXPECT_EQ((LivenessRange{LivenessPosition(2), LivenessPosition(4)}),
                  allocation.bundles()[2].fragments[0].range);
        ASSERT_TRUE(
            allocation.locations().location_for(BundleId(2)).is_spill_slot());
        EXPECT_EQ(
            SpillSlotId(0),
            allocation.locations().location_for(BundleId(2)).spill_slot());
        ASSERT_EQ(2u, allocation.transfers().sets().size());
        EXPECT_EQ(TransferPoint::before_instruction(call),
                  allocation.transfers().sets()[0].point);
        EXPECT_EQ(TransferPoint::before_instruction(return_instruction),
                  allocation.transfers().sets()[1].point);

        constexpr uint32_t max_spills = (uint32_t{1} << 28) - 4;
        auto largest = AllocationFrameLayout::create(*graph, max_spills);
        ASSERT_TRUE(largest);
        EXPECT_EQ(INT32_MIN, largest.value()
                                 .resolve(ProgramLocation::spill_slot(
                                     SpillSlotId(max_spills - 1)))
                                 .stack()
                                 .byte_offset());
        auto overflow = AllocationFrameLayout::create(*graph, max_spills + 1);
        ASSERT_FALSE(overflow);
        EXPECT_EQ(RegisterAllocationError::FrameOffsetOverflow,
                  overflow.error());

        auto result = allocate_registers(*graph, constraints);
        ASSERT_TRUE(result);
        auto &published = result.value();
        auto output =
            materialize_cfg(session, *graph, published.transfers(),
                            constraints.target().materialization_scratch());
        EXPECT_EQ(1u, published.managed_frame_spill_extent());
        const auto &schedule = published.transfers();
        const EffectiveAssignments assignments(
            std::move(published).take_occurrences(), std::move(output.overlay));
        EXPECT_EQ(
            PhysicalLocation::reg(x1),
            assignments.input(
                call, TrustedHandlerCallInstruction::arguments_operand_index));
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  assignments.input(
                      return_instruction,
                      BareReturnInstruction::return_value_operand_index));
        auto phases = schedule.before(call.id());
        ASSERT_EQ(2u, phases.size());
        ASSERT_EQ(1u, phases[0].get().size());
        ASSERT_EQ(1u, phases[1].get().size());
        auto spill =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -40});
        auto source = allocation.locations().physical_location_for(BundleId(0));
        EXPECT_EQ((Transfer{AllocationType::GPR64Raw, source, spill}),
                  phases[0].get()[0]);
        ASSERT_TRUE(phases[0].get()[0].destination.is_stack());
        EXPECT_EQ(StackLocationKind::SpillSlot,
                  phases[0].get()[0].destination.stack().kind());
        EXPECT_EQ((Transfer{AllocationType::GPR64Raw, spill,
                            PhysicalLocation::reg(x1)}),
                  phases[1].get()[0]);
        auto composed = materializer::compose_transfers(phases);
        ASSERT_FALSE(composed.empty());
        for(const Transfer &transfer: composed)
        {
            EXPECT_EQ(source, transfer.source);
        }
        auto reload = schedule.before(return_instruction.id());
        ASSERT_EQ(1u, reload.size());
        ASSERT_EQ(1u, reload[0].get().size());
        EXPECT_EQ((Transfer{AllocationType::GPR64Raw, spill,
                            PhysicalLocation::reg(x0)}),
                  reload[0].get()[0]);

        auto *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(5u, rebuilt->instruction_ids().size());
        // The resolver forwards the value to the fixed operand directly
        // from the incoming register. Only the use after the call reloads.
        expect_register_move(rebuilt->instruction_at(0), x1, source.reg());
        ASSERT_EQ(InstructionKind::RegisterStoreStack,
                  rebuilt->instruction_at(1).kind());
        auto store =
            rebuilt->instruction_at(1).as<RegisterStoreStackInstruction>();
        EXPECT_EQ(source.reg(), store.source());
        EXPECT_EQ(StackLocationKind::SpillSlot, store.destination().kind());
        EXPECT_EQ(-40, store.destination().byte_offset());
        EXPECT_EQ(call.id(), rebuilt->instruction_ids()[2]);
        ASSERT_EQ(InstructionKind::RegisterLoadStack,
                  rebuilt->instruction_at(3).kind());
        auto load =
            rebuilt->instruction_at(3).as<RegisterLoadStackInstruction>();
        EXPECT_EQ(StackLocationKind::SpillSlot, load.source().kind());
        EXPECT_EQ(-40, load.source().byte_offset());
        EXPECT_EQ(x0, load.destination());
        EXPECT_EQ(return_instruction.id(), rebuilt->instruction_ids()[4]);
    }

    TEST(JitRegisterAllocator, SpillsUnrelatedValueAcrossTrustedCall)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction argument =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction live_through =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<TaggedValueRef, 1> arguments = {TaggedValueRef(argument)};
        TrustedHandlerCallInstruction call =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, arguments, allocator_test_trusted_target());
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(live_through));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.push_back(trusted_call_constraints(call));
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        EXPECT_EQ(1u, allocation.spill_slot_count());
        size_t spill_bundle_count = 0;
        for(size_t index = 0; index < allocation.bundles().size(); ++index)
        {
            ProgramLocation location =
                allocation.locations().location_for(BundleId(index));
            if(!location.is_spill_slot())
            {
                continue;
            }
            ++spill_bundle_count;
            ASSERT_EQ(1u, allocation.bundles()[index].fragments.size());
            LiveRangeId source =
                allocation.bundles()[index].fragments[0].source;
            EXPECT_EQ(
                live_through.id(),
                prepared.live_ranges()[source.value()].origin.instruction_id());
        }
        EXPECT_EQ(1u, spill_bundle_count);

        auto result = allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result.has_error());
        EXPECT_EQ(RegisterAllocationError::MissingBytecodeStateOrder,
                  result.error());
    }

    TEST(JitRegisterAllocator, SpillsF64ValueAcrossClobberingBox)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterF64Instruction source =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterF64Instruction live_through =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(source));
        MovF64Instruction use = builder.emplace_instruction<MovF64Instruction>(
            entry, F64Ref(live_through));
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(box));
        ControlFlowGraph *graph = builder.finalize();

        RegisterSet clobbers;
        clobbers.insert(v0);
        clobbers.insert(v1);
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(source, std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(v0)});
        overrides.emplace_back(live_through,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(v1)});
        overrides.emplace_back(
            box,
            std::vector<ProgramValueUseConstraint>{
                {BoxF64Instruction::source_operand_index, AccessTiming::Early,
                 LocationRequirement::fixed_operand_copy(v0)}},
            ResultConstraint{AccessTiming::Late, fixed(x0)},
            std::vector<TemporaryConstraint>{}, clobbers,
            CallLocalSpillPolicy::Allow);
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        constexpr std::array gprs = {x0};
        constexpr std::array simds = {v0, v1};
        AllocationConstraints constraints(allocator_test_target(gprs, simds),
                                          std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        EXPECT_EQ(1u, allocation.spill_slot_count());
        bool found_live_through_spill = false;
        for(size_t index = 0; index < allocation.bundles().size(); ++index)
        {
            ProgramLocation location =
                allocation.locations().location_for(BundleId(index));
            if(!location.is_spill_slot())
            {
                continue;
            }
            ASSERT_EQ(1u, allocation.bundles()[index].fragments.size());
            LiveRangeId spilled_source =
                allocation.bundles()[index].fragments[0].source;
            found_live_through_spill |=
                prepared.live_ranges()[spilled_source.value()]
                    .origin.instruction_id() == live_through.id();
        }
        EXPECT_TRUE(found_live_through_spill);
        EXPECT_EQ(2u, allocation.transfers().sets().size());
        EXPECT_EQ(TransferPoint::before_instruction(box),
                  allocation.transfers().sets()[0].point);
        EXPECT_EQ(TransferPoint::before_instruction(use),
                  allocation.transfers().sets()[1].point);
    }

    TEST(JitRegisterAllocator, RejectsSpillCarrierWithObservableCallOperand)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<TaggedValueRef, 1> arguments = {TaggedValueRef(parameter)};
        TrustedHandlerCallInstruction call =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, arguments, allocator_test_trusted_target());
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        RegisterSet clobbers;
        clobbers.insert(x1);
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(
            call,
            std::vector<ProgramValueUseConstraint>{
                {TrustedHandlerCallInstruction::arguments_operand_index,
                 AccessTiming::Early,
                 LocationRequirement::any_register(RegisterClass::GPR)}},
            ResultConstraint{AccessTiming::Late, fixed(x0)},
            std::vector<TemporaryConstraint>{}, clobbers,
            CallLocalSpillPolicy::Allow);
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result.has_error());
        EXPECT_EQ(RegisterAllocationError::RequiresSplittingOrSpilling,
                  assignment_result.error());

        auto result = allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result.has_error());
        EXPECT_EQ(RegisterAllocationError::RequiresSplittingOrSpilling,
                  result.error());
    }

    TEST(JitRegisterAllocator, SeparatesTouchingSimdAndGprSpills)
    {
        test::VmTestContext context;
        auto *code = context.compile_file(L"pass");
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        auto *entry = builder.emplace_block();

        // Occupy all eight call-preserved GPRs across both boxing calls.
        std::vector<TaggedValueRef> live;
        for(int i = 0; i < 8; ++i)
        {
            live.push_back(
                emplace_constant(builder, entry, Value::from_smi(i)));
        }
        auto value = builder.emplace_instruction<ConstF64Instruction>(
            entry, uint64_t{0});
        auto first = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(value));
        auto add = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(value), F64Ref(value));
        auto second =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(add));
        auto combined = live.front();
        for(size_t i = 1; i < live.size(); ++i)
        {
            combined =
                TaggedValueRef(builder.emplace_instruction<AndSMIInstruction>(
                    entry, combined, live[i]));
        }
        auto equal = builder.emplace_instruction<IsInstruction>(
            entry, TaggedValueRef(first), TaggedValueRef(second));
        builder.emplace_instruction<IsInstruction>(entry, combined,
                                                   TaggedValueRef(equal));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(first));
        auto *graph = builder.finalize();

        auto constraints = make_aarch64_allocation_constraints(*graph);
        // The SIMD reload and the store of the first box result meet at add.
        expect_separate_spill_slots(*graph, constraints, add.id(),
                                    RegisterClass::SIMD);
    }

    TEST(JitRegisterAllocator, SeparatesTouchingGprSpills)
    {
        test::VmTestContext context;
        auto *code = context.compile_file(L"pass");
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        auto *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array first_args{TaggedValueRef(parameter)};
        auto first = builder.emplace_instruction<TrustedHandlerCallInstruction>(
            entry, first_args, allocator_test_trusted_target());
        auto use = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(parameter), TaggedValueRef(parameter));
        std::array second_args{TaggedValueRef(first)};
        auto second =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, second_args, allocator_test_trusted_target());
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(first));
        auto *graph = builder.finalize();
        constexpr std::array registers{x0, x1};
        auto constraints = gpr_constraints(
            registers,
            {trusted_call_constraints(first), trusted_call_constraints(second),
             InstructionAllocationConstraints(
                 ret, {{0, AccessTiming::Early, fixed(x0)}})});
        expect_separate_spill_slots(*graph, constraints, use.id(),
                                    RegisterClass::GPR);
    }

    TEST(JitRegisterAllocator, ReusesCallLocalSpillSlots)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction first =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<TaggedValueRef, 1> first_arguments = {TaggedValueRef(first)};
        TrustedHandlerCallInstruction first_call =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, first_arguments, allocator_test_trusted_target());
        builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(first), TaggedValueRef(first));
        ConstInstruction second = builder.emplace_instruction<ConstInstruction>(
            entry, Value::from_smi(7));
        std::array<TaggedValueRef, 1> second_arguments = {
            TaggedValueRef(second)};
        TrustedHandlerCallInstruction second_call =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, second_arguments, allocator_test_trusted_target());
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(second));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.push_back(trusted_call_constraints(first_call));
        overrides.push_back(trusted_call_constraints(second_call));
        overrides.emplace_back(
            return_instruction,
            std::vector<ProgramValueUseConstraint>{
                {BareReturnInstruction::return_value_operand_index,
                 AccessTiming::Early, fixed(x0)}});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        EXPECT_EQ(1u, allocation.spill_slot_count());
        size_t spill_bundle_count = 0;
        for(size_t index = 0; index < allocation.bundles().size(); ++index)
        {
            ProgramLocation location =
                allocation.locations().location_for(BundleId(index));
            if(location.is_spill_slot())
            {
                ++spill_bundle_count;
                EXPECT_EQ(SpillSlotId(0), location.spill_slot());
            }
        }
        EXPECT_EQ(2u, spill_bundle_count);
    }

    TEST(JitRegisterAllocator, SplitsBeforeAClobberedFixedRegister)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::span<const ProgramValueRef> captured;
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{7});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        RegisterSet clobbers;
        clobbers.insert(x0);
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(parameter,
                               std::vector<ProgramValueUseConstraint>{},
                               ResultConstraint{AccessTiming::Late, fixed(x0)});
        overrides.emplace_back(
            snapshot, std::vector<ProgramValueUseConstraint>{}, std::nullopt,
            std::vector<TemporaryConstraint>{}, clobbers);
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));
        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        auto assignment_result = assign_bundles(prepared, constraints);

        ASSERT_TRUE(assignment_result);
        RegisterAllocationResult allocation =
            std::move(assignment_result).value();
        ASSERT_EQ(2u, allocation.bundles().size());
        EXPECT_EQ((LivenessRange{LivenessPosition(1), LivenessPosition(2)}),
                  allocation.bundles()[0].fragments[0].range);
        EXPECT_EQ((LivenessRange{LivenessPosition(2), LivenessPosition(5)}),
                  allocation.bundles()[1].fragments[0].range);
        EXPECT_EQ(x0, allocation.locations().location_for(BundleId(0)).reg());
        EXPECT_EQ(x1, allocation.locations().location_for(BundleId(1)).reg());
        ASSERT_EQ(1u, allocation.transfers().sets().size());
        const BundleTransferSet &set = allocation.transfers().sets().front();
        EXPECT_EQ(TransferPoint::before_instruction(snapshot), set.point);
        ASSERT_EQ(1u, set.transfers.size());
        EXPECT_EQ(BundleId(0), set.transfers[0].source);
        EXPECT_EQ(BundleId(1), set.transfers[0].destination);
    }

    TEST(JitRegisterAllocator, PreparesTemporaryAndClobberReservations)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef result(builder.emplace_instruction<AndSMIInstruction>(
            entry, parameter, parameter));
        builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();

        RegisterSet clobbers;
        clobbers.insert(x2);
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(
            graph->storage()->instruction(result.instruction_id()),
            std::vector<ProgramValueUseConstraint>{}, std::nullopt,
            std::vector<TemporaryConstraint>{TemporaryConstraint(fixed(x1))},
            clobbers);
        AllocationConstraints constraints(allocator_test_target(),
                                          std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_EQ(3u, prepared.live_ranges().size());
        const LiveRange &temporary = prepared.live_ranges()[2];
        EXPECT_EQ(LiveRangeOrigin::Kind::Temporary, temporary.origin.kind());
        EXPECT_EQ(2u, temporary.range.start.value());
        EXPECT_EQ(4u, temporary.range.end.value());
        ASSERT_EQ(1u, temporary.fixed_constraints.size());
        EXPECT_EQ(
            x1,
            prepared.fixed_constraints()[temporary.fixed_constraints[0].value()]
                .location.reg());

        ASSERT_EQ(1u, prepared.clobbers().size());
        EXPECT_EQ(3u, prepared.clobbers()[0].range.start.value());
        EXPECT_EQ(4u, prepared.clobbers()[0].range.end.value());
        EXPECT_EQ(x2, prepared.clobbers()[0].reg);

        auto allocation = assign_bundles(prepared, constraints);
        ASSERT_TRUE(allocation);
        auto layout = AllocationFrameLayout::create(
            *graph, allocation.value().spill_slot_count());
        ASSERT_TRUE(layout);
        auto published =
            publish_allocation(prepared, allocation.value(), layout.value());
        verify_published_allocation(*graph, prepared, allocation.value(),
                                    constraints, published);
        const auto &assignments = published.assignments();
        auto op = graph->storage()->instruction(result.instruction_id());
        EXPECT_EQ(
            PhysicalLocation::reg(x1),
            assignments.at(regalloc::OccurrenceAnchor::temporary(op.id(), 0)));
        EXPECT_EQ(
            assignments.at(
                regalloc::OccurrenceAnchor::result(parameter.instruction_id())),
            assignments.at(regalloc::OccurrenceAnchor::operand(op.id(), 0)));
        EXPECT_EQ(
            assignments.at(
                regalloc::OccurrenceAnchor::result(parameter.instruction_id())),
            assignments.at(regalloc::OccurrenceAnchor::operand(op.id(), 1)));
    }

    TEST(JitRegisterAllocator, GivesDeadDefinitionsMinimalRanges)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<UninitializedInstruction>(entry);
        TaggedValueRef result = emplace_constant(builder, entry, Value::None());
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();
        AllocationConstraints constraints =
            allocator_test_constraints({parameter}, return_instruction);

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_EQ(3u, prepared.live_ranges().size());
        EXPECT_EQ(1u, prepared.live_ranges()[0].range.length());
        EXPECT_EQ(1u, prepared.live_ranges()[1].range.length());
        EXPECT_EQ(std::numeric_limits<uint64_t>::max(),
                  prepared.bundles()[0].spill_weight);
        EXPECT_EQ(std::numeric_limits<uint64_t>::max() - 1,
                  prepared.bundles()[1].spill_weight);
    }

    TEST(JitRegisterAllocator,
         KeepsDeadEarlyDefinitionsLiveUntilNextInstruction)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        Instruction early_definition =
            builder.emplace_instruction<UninitializedInstruction>(entry);
        TaggedValueRef result = emplace_constant(builder, entry, Value::None());
        builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(
            early_definition, std::vector<ProgramValueUseConstraint>{},
            ResultConstraint{
                AccessTiming::Early,
                LocationRequirement::any_register(RegisterClass::GPR)});
        constexpr std::array registers = {x0, x1};
        AllocationConstraints constraints =
            gpr_constraints(registers, std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_FALSE(prepared.live_ranges().empty());
        const LiveRange &early_range = prepared.live_ranges().front();
        EXPECT_EQ(early_definition.id(), early_range.origin.instruction_id());
        EXPECT_EQ(2u, early_range.range.start.value());
        EXPECT_EQ(4u, early_range.range.end.value());
    }

    TEST(JitRegisterAllocator, GivesSparseLongRangesNonzeroSpillWeight)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        for(size_t index = 0; index < 5000; ++index)
        {
            builder.emplace_instruction<UninitializedInstruction>(entry);
        }
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(entry,
                                                               parameter);
        ControlFlowGraph *graph = builder.finalize();
        AllocationConstraints constraints = allocator_test_constraints(
            {builder.storage()->instruction(parameter.instruction_id())},
            return_instruction);

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_FALSE(prepared.bundles().empty());
        EXPECT_EQ(1u, prepared.bundles().front().spill_weight);
    }

    TEST(JitRegisterAllocator, DerivesRegisterClassesFromRepresentations)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        F64Ref parameter(
            builder.emplace_parameter<ParameterF64Instruction>(entry));
        F64Ref sum(builder.emplace_instruction<AddF64Instruction>(
            entry, parameter, parameter));
        TaggedValueRef boxed(
            builder.emplace_instruction<BoxF64Instruction>(entry, sum));
        builder.emplace_instruction<BareReturnInstruction>(entry, boxed);
        ControlFlowGraph *graph = builder.finalize();

        constexpr std::array gprs = {x0, x1, x2};
        constexpr std::array simds = {v0, v1};
        AllocationConstraints constraints(allocator_test_target(gprs, simds),
                                          {});

        auto prepared_result = prepare_register_allocation(*graph, constraints);
        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();

        ASSERT_EQ(3u, prepared.live_ranges().size());
        EXPECT_EQ(RegisterClass::SIMD,
                  prepared.live_ranges()[0].register_class);
        EXPECT_EQ(RegisterClass::SIMD,
                  prepared.live_ranges()[1].register_class);
        EXPECT_EQ(RegisterClass::GPR, prepared.live_ranges()[2].register_class);
    }

    TEST(JitRegisterAllocator, RejectsExecutableSnapshotConsumers)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        std::array<ProgramValueRef, 1> captured = {parameter};
        SnapshotRef snapshot(builder.emplace_instruction<SnapshotInstruction>(
            entry, std::span<const ProgramValueRef>(captured),
            BytecodePCOffset{7}));
        builder.emplace_instruction<ResumeInInterpreterInstruction>(entry,
                                                                    snapshot);
        ControlFlowGraph *graph = builder.finalize();
        AllocationConstraints constraints(allocator_test_target(), {});

        auto prepared = prepare_register_allocation(*graph, constraints);

        ASSERT_TRUE(prepared.has_error());
        EXPECT_EQ(RegisterAllocationError::UnsupportedSnapshotConsumer,
                  prepared.error());
    }

    TEST(JitRegisterAllocator, MergesSameAsInputAffinity)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        MovInstruction move =
            builder.emplace_instruction<MovInstruction>(entry, parameter);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        ControlFlowGraph *graph = builder.finalize();

        std::vector<InstructionAllocationConstraints> overrides;
        overrides.emplace_back(
            move, std::vector<ProgramValueUseConstraint>{},
            ResultConstraint{AccessTiming::Late,
                             LocationRequirement::same_as_input(0)});
        AllocationConstraints constraints(allocator_test_target(),
                                          std::move(overrides));

        auto prepared_result = prepare_register_allocation(*graph, constraints);

        ASSERT_TRUE(prepared_result);
        PreparedAllocationProblem prepared = std::move(prepared_result).value();
        ASSERT_EQ(1u, prepared.bundle_affinities().size());
        const BundleAffinity &affinity = prepared.bundle_affinities().front();
        EXPECT_EQ(BundleAffinityKind::SameAsInput, affinity.kind);
        EXPECT_EQ(nullptr, affinity.edge);
        EXPECT_EQ(0u, affinity.argument_index);
        ASSERT_EQ(1u, prepared.bundles().size());
        ASSERT_EQ(2u, prepared.bundles().front().fragments.size());
    }

}  // namespace cl::jit
