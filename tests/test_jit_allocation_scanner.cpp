#include "jit/regalloc/live_range_scanner.h"

#include "allocation_differential/format.h"
#include "jit/aarch64_allocation_constraints.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit/graph_rewriter.h"
#include "jit/regalloc/allocator.h"
#include "jit/regalloc/assignment.h"
#include "jit/regalloc/packing.h"
#include "jit/regalloc/publication.h"
#include "jit/register_allocation_error.h"
#include "jit/register_transfer_schedule.h"
#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"
#include "jit_transfer_verifier.h"
#include "object_model/value.h"
#include "runtime/trusted_handler.h"
#include "test_helpers.h"

#include <absl/container/flat_hash_map.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cl::jit::regalloc
{
    namespace
    {
        using Anchor = OccurrenceAnchor;
        using AnchorMap = absl::flat_hash_map<Anchor, Anchor>;

        // Compare by anchor, independently of numbering, range IDs and scan
        // order. A use must belong to the range of its supplying definition.
        ::testing::AssertionResult
        check_scan(const ControlFlowGraph &graph,
                   const AllocationConstraints &constraints,
                   const LiveRangeScan &scan)
        {
            if(!well_formed(constraints.target(), scan))
                return ::testing::AssertionFailure() << "Malformed scan";
            if(!feasible(constraints.target(), scan))
                return ::testing::AssertionFailure() << "Infeasible scan";

            AnchorMap origins;
            AnchorMap connections;
            for(const LiveRange &range: scan.live_ranges)
                for(const Occurrence &o: range.occurrences)
                    origins.emplace(o.anchor, range.occurrences.front().anchor);
            for(const Connection &c: scan.connections)
                connections.emplace(scan.occurrence(c.source).anchor,
                                    scan.occurrence(c.destination).anchor);

            AnchorMap expected_origins;
            AnchorMap expected_connections;
            absl::flat_hash_map<InstructionId, InstructionId> aliases;
            const auto supplier = [&](InstructionId id) {
                const auto it = aliases.find(id);
                return it == aliases.end() ? id : it->second;
            };
            const auto define = [&](Anchor anchor) {
                expected_origins.emplace(anchor, anchor);
            };
            for(const Block *block: graph.blocks())
            {
                for(InstructionId parameter: block->parameter_ids())
                    define(Anchor::result(parameter));
                for(Instruction instruction: block->instructions())
                {
                    const InstructionId id = instruction.id();
                    const bool forwarding =
                        instruction_kind_metadata(instruction.kind())
                            .result_definition_kind ==
                        ResultDefinitionKind::ForwardingDef;
                    if(instruction.result_class() ==
                           ResultClass::ProgramValue &&
                       !forwarding)
                        define(Anchor::result(id));
                    visit_operand_references(
                        instruction, [&](uint32_t index, OperandClass cls,
                                         ValueRepresentationRequirement,
                                         InstructionId input) {
                            if(cls != OperandClass::ProgramValue)
                                return;
                            const InstructionId origin = supplier(input);
                            expected_origins.emplace(Anchor::operand(id, index),
                                                     Anchor::result(origin));
                            if(forwarding && index == 0)
                                aliases.emplace(id, origin);
                        });
                }
            }
            // Walk incoming arms after resolving all aliases, including
            // backedges.
            for(const Block *block: graph.blocks())
                for(const BlockEdge *edge: block->predecessor_edges())
                {
                    if(edge->arguments().size() !=
                       block->parameter_ids().size())
                        return ::testing::AssertionFailure()
                               << "Edge arity mismatch";
                    for(size_t i = 0; i < edge->arguments().size(); ++i)
                    {
                        const Anchor arg = Anchor::edge_argument(edge->id(), i);
                        const auto input =
                            edge->arguments()[i].instruction_id();
                        expected_origins.emplace(
                            arg, Anchor::result(supplier(input)));
                        expected_connections.emplace(
                            arg, Anchor::result(block->parameter_ids()[i]));
                    }
                }
            for(const auto &override: constraints.instruction_overrides())
            {
                const InstructionId id = override.instruction_id();
                for(size_t i = 0; i < override.temporaries().size(); ++i)
                    define(Anchor::temporary(id, i));
                for(size_t i = 0; i < override.clobbers().size(); ++i)
                    define(Anchor::clobber(id, i));
                const auto &result = override.result_override();
                if(result &&
                   result->requirement.kind() ==
                       cl::jit::LocationRequirement::Kind::SameAsInput)
                    expected_connections.emplace(
                        Anchor::operand(id, result->requirement.input_index()),
                        Anchor::result(id));
            }
            if(origins != expected_origins)
                return ::testing::AssertionFailure()
                       << "Occurrence or supplying definition mismatch";
            if(connections != expected_connections)
                return ::testing::AssertionFailure()
                       << "Argument or reused operand connection mismatch";
            return ::testing::AssertionSuccess();
        }

        void check_round_trip(const AllocationTarget &target,
                              const ScanResult &result)
        {
            const LiveRangeScan &scan = result.scan;
            const std::string json =
                differential::serialize_problem(target, result);
            ::testing::Test::RecordProperty("allocation_problem", json);
            const auto decoded = differential::parse_problem(json);
            for(RegisterClass cls: {RegisterClass::GPR, RegisterClass::SIMD})
            {
                const auto &before = target.register_class(cls);
                const auto &after = decoded.target.register_class(cls);
                EXPECT_EQ(before.allocation_order(), after.allocation_order());
                EXPECT_EQ(before.scratch().saved, after.scratch().saved);
                EXPECT_EQ(before.scratch().temporary,
                          after.scratch().temporary);
            }
            EXPECT_EQ(result.frequencies, decoded.frequencies);
            ASSERT_EQ(scan.live_ranges.size(), decoded.scan.live_ranges.size());
            for(size_t i = 0; i < scan.live_ranges.size(); ++i)
            {
                SCOPED_TRACE(i);
                const LiveRange &before = scan.live_ranges[i];
                const LiveRange &after = decoded.scan.live_ranges[i];
                ASSERT_EQ(before.type, after.type);
                ASSERT_EQ(before.occurrences.size(), after.occurrences.size());
                for(size_t j = 0; j < before.occurrences.size(); ++j)
                {
                    SCOPED_TRACE(j);
                    const Occurrence &a = before.occurrences[j];
                    const Occurrence &b = after.occurrences[j];
                    EXPECT_EQ(a.position, b.position);
                    EXPECT_EQ(a.kind, b.kind);
                    EXPECT_EQ(a.anchor, b.anchor);
                    ASSERT_EQ(a.requirement.kind(), b.requirement.kind());
                    EXPECT_EQ(a.requirement.benefits_from_register(),
                              b.requirement.benefits_from_register());
                    if(const auto *fixed = a.requirement.fixed_location_if())
                        EXPECT_EQ(storage(before.type, *fixed),
                                  storage(after.type,
                                          b.requirement.fixed_location()));
                }
            }
            ASSERT_EQ(scan.connections.size(), decoded.scan.connections.size());
            for(size_t i = 0; i < scan.connections.size(); ++i)
            {
                const Connection &a = scan.connections[i];
                const Connection &b = decoded.scan.connections[i];
                EXPECT_EQ(a.source, b.source);
                EXPECT_EQ(a.destination, b.destination);
                EXPECT_EQ(a.frequency, b.frequency);
            }
        }

        void
        check_published_occurrences(const LiveRangeScan &scan,
                                    const PackedProblem &problem,
                                    const RegisterAllocationResult &assigned,
                                    const OccurrenceAssignments &locations)
        {
            absl::flat_hash_map<Anchor, AllocationType> types;
            for(const LiveRange &range: scan.live_ranges)
                for(const Occurrence &o: range.occurrences)
                {
                    types.emplace(o.anchor, range.type);
                    ASSERT_TRUE(locations.contains(o.anchor));
                    if(const auto *fixed = o.requirement.fixed_location_if())
                        EXPECT_EQ(*fixed, locations.at(o.anchor));
                }
            EXPECT_EQ(types.size(), locations.size());

            // Look up each owner independently by binary search, including
            // when adjacent slices have the same occurrence indices.
            for(size_t i = 0; i < problem.bundles.size(); ++i)
            {
                const BundleId id(static_cast<uint32_t>(i));
                const Bundle &bundle = problem.bundle(id);
                for(OccurrenceIndex k = 0; k < bundle.occurrences.size(); ++k)
                {
                    const Anchor anchor = bundle.occurrences[k].anchor;
                    EXPECT_EQ(types.at(anchor), bundle.type);
                    EXPECT_EQ(locations.at(anchor), assigned.location({id, k}));
                }
            }
        }

        PackedProblem check_and_pack(const AllocationTarget &target,
                                     ScanResult scanned)
        {
            order_connections_for_packing(scanned.scan);
            check_round_trip(target, scanned);
            return finalize(target, scanned.scan, pack(scanned.scan),
                            scanned.frequencies);
        }

        void check_transfer_sequences(const ControlFlowGraph &graph,
                                      const RegisterTransferSchedule &schedule)
        {
            const auto check = [](const TransferSequence &first,
                                  const TransferSequence &second) {
                for(const ParallelTransfer &phase: first)
                    test::check_parallel_transfer(phase);
                for(const ParallelTransfer &phase: second)
                    test::check_parallel_transfer(phase);
                verify_transfer_sequence(first, second);
            };
            for(const Block *block: graph.blocks())
            {
                auto entry = schedule.entry(block->id());
                for(InstructionId id: block->instruction_ids())
                {
                    check(entry, schedule.before(id));
                    entry.clear();
                }
                const auto exit = schedule.exit(block->id());
                for(const BlockEdge *edge: block->block_successor_edges())
                    check(exit, schedule.edge(edge->id()));
            }
        }

        void check_allocation(const ControlFlowGraph &graph,
                              const AllocationConstraints &constraints,
                              const ScanResult &scanned)
        {
            const auto &target = constraints.target();
            const PackedProblem problem = check_and_pack(target, scanned);
            const auto result = assign(target, problem, scanned.frequencies);
            ASSERT_TRUE(result);
            const RegisterAllocation published =
                publish(graph, problem, *result, scanned.reference_map_sites,
                        FrameLayout(constraints.incoming_parameter_slots(),
                                    result.value().managed_frame_spill_extent(),
                                    constraints.outgoing_argument_slots()));
            check_published_occurrences(scanned.scan, problem, *result,
                                        published.occurrence_assignments);
            check_transfer_sequences(graph, published.transfer_schedule);
        }
    }  // namespace

    TEST(JitAllocationScanner, PublishesOperandFreePollsInPositionOrder)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        const ReferenceMapId empty = builder.emplace_reference_map();
        const ReferenceMapId unused = builder.emplace_reference_map();
        const ReferenceMapId live = builder.emplace_reference_map();
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<PollWithRefMapInstruction>(entry, live);
        auto unboxed = builder.emplace_instruction<UnboxF64Instruction>(
            entry, TaggedValueRef(value));
        builder.emplace_instruction<PollWithRefMapInstruction>(entry, empty);
        auto boxed = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(unboxed));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(boxed));
        const auto &graph = *builder.finalize();
        const AllocationConstraints constraints(test::target, {});
        const auto scanned = scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const auto &sites = scanned.value().reference_map_sites;
        ASSERT_EQ(2u, sites.size());
        EXPECT_EQ(2u, sites[0].position);
        EXPECT_EQ(live, sites[0].id);
        EXPECT_EQ(6u, sites[1].position);
        EXPECT_EQ(empty, sites[1].id);
        ASSERT_TRUE(check_scan(graph, constraints, scanned.value().scan));
        check_allocation(graph, constraints, scanned.value());

        // Only the unboxed double survives the second poll.
        auto result = allocate_and_materialize(session, graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        ASSERT_EQ(3u, output.graph->reference_map_count());
        const auto roots = output.graph->reference_map(live);
        ASSERT_EQ(1u, roots.size());
        EXPECT_EQ(output.assignments.result(value.id()), roots.front());
        EXPECT_TRUE(output.graph->reference_map(empty).empty());
        EXPECT_TRUE(output.graph->reference_map(unused).empty());
        EXPECT_TRUE(graph.reference_map(live).empty());
    }

    TEST(JitAllocationDriver, RemovingAllPollsLeavesOnlyUnusedMaps)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        const ReferenceMapId id = builder.emplace_reference_map();
        builder.emplace_instruction<PollWithRefMapInstruction>(entry, id);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        auto &graph = *builder.finalize();
        GraphRewriter rewriter(session, graph);
        rewriter.rewrite_instructions(
            InstructionTraversal(),
            [](RewriteContext &, const GraphQueries &, const Block &,
               const Instruction &instruction) {
                return instruction.has_reference_map() ? RewriteResult::erase()
                                                       : RewriteResult::keep();
            });
        const AllocationConstraints constraints(test::target, {});
        const auto scanned = scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        EXPECT_TRUE(scanned.value().reference_map_sites.empty());
        auto result = allocate_and_materialize(session, graph, constraints);
        ASSERT_TRUE(result);
        ASSERT_EQ(1u, result.value().graph->reference_map_count());
        EXPECT_TRUE(result.value().graph->reference_map(id).empty());
    }

#ifdef NDEBUG
    // Debug verifies the graph at rewrite commit. Release must catch a
    // malformed rewrite in the scanner even when no value spans the poll.
    TEST(JitAllocationScannerValidation, RejectsInvalidMapIdBeforePublication)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto value =
            builder.emplace_instruction<ConstInstruction>(entry, Value::None());
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        auto &graph = *builder.finalize();
        struct InsertInvalidPoll
        {
            RewriteInsertion at_block_entry(RewriteContext &context,
                                            const GraphQueries &, const Block &)
            {
                return RewriteInsertion::insert(
                    {context.make_instruction<PollWithRefMapInstruction>(
                        ReferenceMapId(0))});
            }
        } insert;
        GraphRewriter rewriter(session, graph);
        rewriter.rewrite_instructions(InstructionTraversal(), insert);
        const AllocationConstraints constraints(test::target, {});
        EXPECT_DEATH((void)scan_live_ranges(graph, constraints),
                     "invalid JIT reference map ID");
    }
#endif

    TEST(JitAllocationDriver, PublishesStraightLineCodeWithoutTransfers)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        const auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        const auto &graph = *builder.finalize();

        const auto result = regalloc::allocate_registers(
            graph, AllocationConstraints(test::target, {}));
        ASSERT_TRUE(result);
        const auto &[occurrence_assignments, transfer_schedule, reference_maps,
                     layout] = result.value();
        EXPECT_TRUE(reference_maps.empty());
        EXPECT_EQ(2u, occurrence_assignments.size());
        const auto location =
            occurrence_assignments.at(Anchor::result(value.id()));
        EXPECT_TRUE(location.is_register());
        EXPECT_EQ(location, occurrence_assignments.at(Anchor::operand(
                                ret.id(), ret.return_value_operand_index)));
        EXPECT_EQ(0u, transfer_schedule.point_count());
        EXPECT_EQ(0u, layout.spill_slots());
    }

    TEST(JitAllocationDriver, ReportsUnsatisfiableEntryConstraints)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto first =
            builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(first));
        const auto &graph = *builder.finalize();

        // All three parameters require registers at entry. Only two are
        // available.
        const AllocationConstraints constraints(test::target, {});
        const auto result = regalloc::allocate_registers(graph, constraints);
        ASSERT_TRUE(result.has_error());
        EXPECT_EQ(RegisterAllocationError::UnsatisfiableRegisterConstraints,
                  result.error());
        const auto materialized =
            regalloc::allocate_and_materialize(session, graph, constraints);
        ASSERT_TRUE(materialized.has_error());
        EXPECT_EQ(result.error(), materialized.error());
    }

    TEST(JitAllocationScanner, DistinguishesBothArmsAtSharedJoin)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *join = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto x = builder.emplace_parameter<ParameterInstruction>(join);
        const auto y = builder.emplace_parameter<ParameterInstruction>(join);
        const auto condition = builder.emplace_instruction<IsInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(b));
        const std::array forward{ProgramValueRef(a), ProgramValueRef(b)};
        const std::array reverse{ProgramValueRef(b), ProgramValueRef(a)};
        BlockEdge *yes = builder.make_block_edge(entry, join, forward);
        BlockEdge *no = builder.make_block_edge(entry, join, reverse);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition), yes, no);
        const auto both = builder.emplace_instruction<AndSMIInstruction>(
            join, TaggedValueRef(x), TaggedValueRef(y));
        builder.emplace_instruction<BareReturnInstruction>(
            join, TaggedValueRef(both));
        const auto &graph = *builder.finalize();
        auto constraints_result = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        LiveRangeScan scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        ASSERT_EQ(4u, scan.connections.size());

        // Both arms have the same target but supply opposite parameter orders.
        const auto result = regalloc::allocate_registers(graph, constraints);
        ASSERT_TRUE(result);
        const auto &locations = result.value().occurrence_assignments;
        size_t moved = 0;
        for(const BlockEdge *edge: {yes, no})
        {
            ParallelTransfer expected;
            for(size_t i = 0; i < join->parameter_ids().size(); ++i)
            {
                const auto from =
                    locations.at(Anchor::edge_argument(edge->id(), i));
                const auto to =
                    locations.at(Anchor::result(join->parameter_ids()[i]));
                if(from != to)
                    expected.push_back({AllocationType::GPR64Tagged, from, to});
            }
            const auto phases =
                result.value().transfer_schedule.edge(edge->id());
            if(expected.empty())
                EXPECT_TRUE(phases.empty());
            else
            {
                ASSERT_EQ(1u, phases.size());
                EXPECT_TRUE(std::ranges::is_permutation(expected,
                                                        phases.front().get()));
                moved += expected.size();
            }
        }
        EXPECT_GT(moved, 0u);

        const auto materialized =
            regalloc::allocate_and_materialize(session, graph, constraints);
        ASSERT_TRUE(materialized);
        const RegisterAllocatedCFG &compiled = materialized.value();
        const auto blocks = compiled.graph->blocks();
        ASSERT_GE(blocks.size(), 2u);
        const auto rebuilt =
            blocks[0]
                ->instruction_at(blocks[0]->instruction_ids().size() - 1)
                .as<ConditionalBranchInstruction>();
        EXPECT_NE(entry->instruction_ids().back(), rebuilt.id());
        EXPECT_EQ(compiled.assignments.frame_layout().project(locations.at(
                      Anchor::operand(entry->instruction_ids().back(),
                                      rebuilt.condition_operand_index))),
                  compiled.assignments.input(rebuilt,
                                             rebuilt.condition_operand_index));
        EXPECT_EQ(condition.id(), rebuilt.condition().instruction_id());
        const auto check_arm = [&](const BlockEdge *original,
                                   const BlockEdge *arm) {
            EXPECT_EQ(original->arguments(), arm->arguments());
            const Block *target = arm->target();
            if(result.value().transfer_schedule.edge(original->id()).empty())
            {
                EXPECT_EQ(blocks[1], target);
                return;
            }
            ASSERT_NE(blocks[1], target);
            ASSERT_GT(target->instruction_ids().size(), 1u);
            EXPECT_EQ(InstructionKind::RegisterMove,
                      target->instruction_at(0).kind());
            ASSERT_EQ(1u, target->block_successor_edges().size());
            EXPECT_EQ(blocks[1], target->block_successor_edges()[0]->target());
        };
        check_arm(yes, rebuilt.true_edge());
        check_arm(no, rebuilt.false_edge());

        // Both corruptions still satisfy the allocator's input contract.
        std::swap(scan.connections[0].destination,
                  scan.connections[1].destination);
        ASSERT_TRUE(well_formed(constraints.target(), scan));
        EXPECT_FALSE(check_scan(graph, constraints, scan));
        std::swap(scan.connections[0].destination,
                  scan.connections[1].destination);
        scan.connections.pop_back();
        ASSERT_TRUE(well_formed(constraints.target(), scan));
        EXPECT_FALSE(check_scan(graph, constraints, scan));
    }

    TEST(JitAllocationScanner, RecordsForwardAndBackedgeEndpointsInScanOrder)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *loop = builder.emplace_block();
        builder.set_loop_depth(loop, 1);
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto x = builder.emplace_parameter<ParameterInstruction>(loop);
        const auto y = builder.emplace_parameter<ParameterInstruction>(loop);
        const std::array initial{ProgramValueRef(a), ProgramValueRef(a)};
        const std::array again{ProgramValueRef(y), ProgramValueRef(x)};
        BlockEdge *forward = builder.make_block_edge(entry, loop, initial);
        BlockEdge *back = builder.make_block_edge(loop, loop, again);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    forward);
        builder.emplace_instruction<UnconditionalBranchInstruction>(loop, back);
        const ControlFlowGraph &graph = *builder.finalize();
        const PhysicalLocation fixed = PhysicalLocation::reg(test::gprs[0]);
        auto constraints_result = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        EXPECT_EQ((std::vector<Frequency>{{0, 1}, {6, 10}}),
                  scanned.value().frequencies);
        ASSERT_EQ(3u, scan.live_ranges.size());
        const LiveRangeOccurrence input{LiveRangeId(0), 0};
        const LiveRangeOccurrence first{LiveRangeId(1), 0};
        const LiveRangeOccurrence second{LiveRangeId(2), 0};
        EXPECT_EQ(OccurrenceAnchor::result(x.id()),
                  scan.occurrence(first).anchor);
        EXPECT_EQ(OccurrenceAnchor::result(y.id()),
                  scan.occurrence(second).anchor);
        EXPECT_EQ(1u, scan.occurrence(input).position);
        EXPECT_EQ(7u, scan.occurrence(first).position);
        EXPECT_EQ(7u, scan.occurrence(second).position);
        EXPECT_EQ(OccurrenceAnchor::result(a.id()),
                  scan.occurrence(input).anchor);
        EXPECT_EQ(fixed, scan.occurrence(input).requirement.fixed_location());
        EXPECT_TRUE(scan.occurrence(first).requirement.kind() ==
                    LocationRequirement::Kind::AnyLocation);

        ASSERT_EQ(4u, scan.connections.size());
        const auto check = [&](size_t i, LiveRangeId range,
                               OccurrenceIndex index, const BlockEdge *edge,
                               size_t argument, Position exit) {
            const Connection &connection = scan.connections[i];
            ASSERT_EQ((LiveRangeOccurrence{range, index}), connection.source);
            EXPECT_EQ(edge == back ? 10u : 1u, connection.frequency);
            EXPECT_FALSE(scan.occurrence(connection.source)
                             .requirement.benefits_from_register());
            EXPECT_EQ(OccurrenceAnchor::result(
                          edge->target()->parameter_ids()[argument]),
                      scan.occurrence(connection.destination).anchor);
            const Occurrence &use = scan.occurrence(connection.source);
            EXPECT_EQ(OccurrenceAnchor::edge_argument(edge->id(), argument),
                      use.anchor);
            EXPECT_EQ(exit, use.position);
            EXPECT_EQ(OccurrenceKind::Use, use.kind);
            EXPECT_TRUE(use.requirement.kind() ==
                        LocationRequirement::Kind::AnyLocation);
        };
        check(0, input.range, 1, forward, 0, 4);
        check(1, input.range, 2, forward, 1, 4);
        check(2, second.range, 1, back, 0, 10);
        check(3, first.range, 1, back, 1, 10);
    }

    TEST(JitAllocationScanner, EdgeMatchingPreservesSameAsInputConnections)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *next_block = builder.emplace_block();
        builder.set_loop_depth(entry, 2);
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto b =
            builder.emplace_parameter<ParameterInstruction>(next_block);
        const auto op = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(a));
        const std::array args{ProgramValueRef(op)};
        BlockEdge *edge = builder.make_block_edge(entry, next_block, args);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        builder.emplace_instruction<BareReturnInstruction>(next_block,
                                                           TaggedValueRef(b));
        const auto &graph = *builder.finalize();
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                op, {},
                ResultConstraint{
                    AccessTiming::Late,
                    cl::jit::LocationRequirement::same_as_input(0)})});
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        ASSERT_EQ(2u, scan.connections.size());
        const Connection &reuse = scan.connections[0];
        const Connection &branch = scan.connections[1];
        EXPECT_EQ(100u, reuse.frequency);
        EXPECT_EQ(1u, branch.frequency);
        const PackedProblem packed = finalize(test::target, scan, pack(scan),
                                              scanned.value().frequencies);
        // Entry parameter and both arithmetic uses benefit at depth two.
        EXPECT_EQ((std::vector<RegisterBenefit>{0, 100, 200, 300}),
                  packed.bundles.front().prefix_benefit);
        EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 0),
                  scan.occurrence(reuse.source).anchor);
        EXPECT_EQ(OccurrenceAnchor::result(op.id()),
                  scan.occurrence(reuse.destination).anchor);
        EXPECT_EQ(reuse.destination.range, branch.source.range);
        EXPECT_EQ(OccurrenceAnchor::edge_argument(edge->id(), 0),
                  scan.occurrence(branch.source).anchor);
        EXPECT_EQ(OccurrenceAnchor::result(b.id()),
                  scan.occurrence(branch.destination).anchor);
    }

    TEST(JitAllocationScanner, ParameterRangesRetainTheirAllocationType)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_parameter<ParameterF64Instruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(a));
        const ControlFlowGraph &graph = *builder.finalize();
        const AllocationConstraints constraints(test::target, {});
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        ASSERT_TRUE(check_scan(graph, constraints, scanned.value().scan));
        check_allocation(graph, constraints, scanned.value());
        const auto &ranges = scanned.value().scan.live_ranges;
        ASSERT_EQ(3u, ranges.size());
        EXPECT_EQ(AllocationType::GPR64Tagged, ranges[0].type);
        EXPECT_EQ(AllocationType::GPR64Raw, ranges[1].type);
        EXPECT_EQ(AllocationType::SIMD64, ranges[2].type);
        ASSERT_EQ(2u, ranges[0].occurrences.size());
        ASSERT_EQ(1u, ranges[1].occurrences.size());
        ASSERT_EQ(1u, ranges[2].occurrences.size());
        for(const LiveRange &range: ranges)
        {
            EXPECT_EQ(OccurrenceKind::Def, range.occurrences.front().kind);
            EXPECT_TRUE(range.occurrences.front().requirement.kind() ==
                        LocationRequirement::Kind::AnyRegister);
        }
    }

    TEST(JitAllocationScanner, AppendsRepeatedOperandsInPhaseOrder)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto op = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(a));
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(op));
        const ControlFlowGraph &graph = *builder.finalize();
        const PhysicalLocation fixed = PhysicalLocation::reg(test::gprs[0]);
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                op,
                {{0, AccessTiming::Late,
                  cl::jit::LocationRequirement::any_location()}},
                ResultConstraint{AccessTiming::Early,
                                 cl::jit::LocationRequirement::fixed(fixed)})});
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const auto &scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        ASSERT_EQ(2u, scan.live_ranges.size());
        const auto &input = scan.live_ranges[0].occurrences;
        ASSERT_EQ(3u, input.size());
        EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 1), input[1].anchor);
        EXPECT_EQ(2u, input[1].position);
        EXPECT_TRUE(input[1].requirement.kind() ==
                    LocationRequirement::Kind::AnyRegister);
        EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 0), input[2].anchor);
        EXPECT_EQ(3u, input[2].position);
        EXPECT_TRUE(input[2].requirement.kind() ==
                    LocationRequirement::Kind::AnyLocation);
        const auto &output = scan.live_ranges[1].occurrences;
        ASSERT_EQ(2u, output.size());
        EXPECT_EQ(OccurrenceAnchor::result(op.id()), output[0].anchor);
        EXPECT_EQ(2u, output[0].position);
        EXPECT_EQ(fixed, output[0].requirement.fixed_location());
    }

    TEST(JitAllocationScanner, GuardAliasesInputAndKeepsLateRecoveryReads)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto captured = builder.make_instruction<ParameterInstruction>();
        std::array values{ProgramValueRef(captured)};
        const auto exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                values, BytecodePCOffset{9});
        std::array params{captured.id()};
        std::array body{exit.id()};
        const auto region = builder.make_side_exit_region(params, body)->id();
        std::array args{ProgramValueRef(a)};
        const auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(a), args, TaggedValueClass::smi(),
                region);
        const auto add =
            builder.emplace_instruction<AddSMIWithSideExitInstruction>(
                entry, TaggedValueRef(guard), TaggedValueRef(a), args, region);
        const auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(add));
        const ControlFlowGraph &graph = *builder.finalize();
        auto constraints_result = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const auto &scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        ASSERT_EQ(2u, scan.live_ranges.size());
        const auto &input = scan.live_ranges[0].occurrences;
        ASSERT_EQ(6u, input.size());
        const auto check = [&](size_t i, Instruction instruction,
                               size_t operand, Position position) {
            EXPECT_EQ(OccurrenceKind::Use, input[i].kind);
            EXPECT_EQ(OccurrenceAnchor::operand(instruction.id(), operand),
                      input[i].anchor);
            EXPECT_EQ(position, input[i].position);
            EXPECT_EQ(position == early(position),
                      input[i].requirement.benefits_from_register());
            if(position == late(position))
                EXPECT_TRUE(input[i].requirement.kind() ==
                            LocationRequirement::Kind::AnyLocation);
            else
                EXPECT_TRUE(input[i].requirement.kind() ==
                            LocationRequirement::Kind::AnyRegister);
        };
        check(1, guard, 0, 2);
        check(2, guard, guard.side_exit_arguments_operand_index, 3);
        check(3, add, 0, 4);
        check(4, add, 1, 4);
        check(5, add, add.side_exit_arguments_operand_index, 5);
        const auto &output = scan.live_ranges[1].occurrences;
        ASSERT_EQ(2u, output.size());
        EXPECT_EQ(OccurrenceAnchor::result(add.id()), output[0].anchor);
        EXPECT_EQ(5u, output[0].position);
        EXPECT_TRUE(output[0].requirement.kind() ==
                    LocationRequirement::Kind::AnyRegister);
        EXPECT_EQ(OccurrenceAnchor::operand(ret.id(), 0), output[1].anchor);
        EXPECT_EQ(6u, output[1].position);
        EXPECT_TRUE(output[1].requirement.kind() ==
                    LocationRequirement::Kind::FixedLocation);

        LiveRangeScan missing_recovery = scan;
        missing_recovery.live_ranges.front().occurrences.pop_back();
        ASSERT_TRUE(well_formed(constraints.target(), missing_recovery));
        EXPECT_FALSE(check_scan(graph, constraints, missing_recovery));
    }

    TEST(JitAllocationScanner, UsesAArch64EntryLocations)
    {
        cl::test::VmTestContext context;
        CodeObject *code = context.compile_file(L"pass\n");
        code->function_signature.n_parameters = 1;
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        Block *entry = builder.emplace_block();
        const auto argument =
            builder.emplace_parameter<ParameterInstruction>(entry);
        const std::array<Instruction, FrameAboveFpSlots> header{
            builder.emplace_parameter<ParameterPointerInstruction>(entry),
            builder.emplace_parameter<ParameterPointerInstruction>(entry)};
        const auto accumulator =
            builder.emplace_parameter<ParameterInstruction>(entry);
        const auto unboxed = builder.emplace_instruction<UnboxF64Instruction>(
            entry, TaggedValueRef(argument));
        const auto sum = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(unboxed), F64Ref(unboxed));
        const auto boxed =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(sum));
        builder.emplace_instruction<ReturnInstruction>(
            entry, TaggedValueRef(boxed), PointerRef(header[0]));
        const auto &graph = *builder.finalize();
        auto constraints_result = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        const auto check = [&](Instruction parameter,
                               PhysicalLocation expected) {
            const auto it = std::ranges::find(
                scan.live_ranges, OccurrenceAnchor::result(parameter.id()),
                [](const LiveRange &range) {
                    return range.occurrences.front().anchor;
                });
            ASSERT_NE(scan.live_ranges.end(), it);
            const Occurrence &def = it->occurrences.front();
            EXPECT_EQ(1u, def.position);
            EXPECT_EQ(expected, def.requirement.fixed_location());
            EXPECT_EQ(expected.is_register(),
                      def.requirement.benefits_from_register());
            if(parameter.id() == header[0].id())
            {
                const auto &read = it->occurrences.back().requirement;
                ASSERT_EQ(LocationRequirement::Kind::AnyLocation, read.kind());
                EXPECT_EQ(RegisterPreference::PreferRegister,
                          read.register_preference());
                EXPECT_TRUE(read.benefits_from_register());
            }
        };
        check(argument, PhysicalLocation::reg({RegisterClass::GPR, 0}));
        check(accumulator, PhysicalLocation::reg({RegisterClass::GPR, 20}));
        for(size_t i = 0; i < header.size(); ++i)
            check(header[i], PhysicalLocation::stack(StackLocation(
                                 StackLocationKind::FrameHeader,
                                 static_cast<int32_t>(i * sizeof(Value)))));
    }

    static void check_clobbers(std::vector<Clobber> reservations)
    {
        using Requirement = cl::jit::LocationRequirement;
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        const auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        const auto &graph = *builder.finalize();
        const auto outgoing = PhysicalLocation::stack(
            {StackLocationKind::OutgoingCallArgument, 32});
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                ret,
                {{ret.return_value_operand_index, AccessTiming::Early,
                  Requirement::fixed(outgoing)}},
                std::nullopt, {}, reservations)});
        const auto result = scan_live_ranges(graph, constraints);
        ASSERT_TRUE(result);
        const auto &scan = result.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        ASSERT_TRUE(feasible(test::target, scan));
        ASSERT_EQ(1u + reservations.size(), scan.live_ranges.size());
        for(size_t i = 0; i < reservations.size(); ++i)
        {
            const LiveRange &range = scan.live_ranges[i + 1];
            ASSERT_EQ(1u, range.occurrences.size());
            const Occurrence &def = range.occurrences.front();
            EXPECT_EQ(Anchor::clobber(ret.id(), i), def.anchor);
            EXPECT_EQ(OccurrenceKind::Def, def.kind);
            EXPECT_EQ((Interval{3, 4}), range.interval());
            EXPECT_EQ(reservations[i].type, range.type);
            EXPECT_EQ(reservations[i].location,
                      def.requirement.fixed_location());
        }
        check_allocation(graph, constraints, result.value());
    }

    TEST(JitAllocationScanner, StackOnlyClobber)
    {
        check_clobbers({{PhysicalLocation::stack(
                             {StackLocationKind::OutgoingCallArgument, 32}),
                         AllocationType::GPR64Tagged}});
    }

    TEST(JitAllocationScanner, ClobbersFollowBackendOrderAndTypes)
    {
        check_clobbers(
            {{PhysicalLocation::stack(
                  {StackLocationKind::OutgoingCallArgument, 32}),
              AllocationType::GPR64Tagged},
             {PhysicalLocation::reg(test::gprs[1]), AllocationType::GPR64Raw},
             {PhysicalLocation::stack(
                  {StackLocationKind::IncomingParameter, 32}),
              AllocationType::SIMD64}});
    }

    TEST(JitAllocationScannerValidation, RejectsInvalidClobberLocations)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        const auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        const auto &graph = *builder.finalize();
        for(PhysicalLocation location:
            {PhysicalLocation::stack({StackLocationKind::SpillSlot, -8}),
             PhysicalLocation::reg(test::simds[0]),
             PhysicalLocation::reg({RegisterClass::GPR, 16})})
        {
            const AllocationConstraints constraints(
                test::target, {InstructionAllocationConstraints(
                                  ret, {}, std::nullopt, {},
                                  {{location, AllocationType::GPR64Raw}})});
            EXPECT_DEATH((void)scan_live_ranges(graph, constraints),
                         "invalid JIT clobber location");
        }
    }

    TEST(JitAllocationScanner, RepeatedCallArgumentsPrecedeClobbers)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{TaggedValueRef(a), TaggedValueRef(a)};
        const auto handler =
            +[](ThreadState *, Value left, Value) { return left; };
        const auto call =
            builder.emplace_instruction<NoSafepointCallInstruction>(
                entry, args,
                NativeCallTarget{erase_trusted_handler_target(handler),
                                 TrustedHandlerEffects::None});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        const auto &graph = *builder.finalize();
        auto constraints_result = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        const auto &input = scan.live_ranges.front().occurrences;
        ASSERT_EQ(3u, input.size());
        for(uint8_t i = 1; i <= 2; ++i)
        {
            EXPECT_EQ(OccurrenceAnchor::operand(
                          call.id(), call.arguments_operand_index + i - 1),
                      input[i].anchor);
            EXPECT_EQ(2u, input[i].position);
            EXPECT_EQ(PhysicalRegister(RegisterClass::GPR, i),
                      input[i].requirement.fixed_location().reg());
        }
        std::vector<Clobber> expected;
        for(const auto &constraint: constraints.instruction_overrides())
            if(constraint.instruction_id() == call.id())
                expected = constraint.clobbers();
        size_t seen = 0;
        for(const LiveRange &range: scan.live_ranges)
        {
            const Occurrence &def = range.occurrences.front();
            if(def.anchor.kind() != OccurrenceAnchor::Kind::Clobber)
                continue;
            EXPECT_EQ(OccurrenceAnchor::clobber(call.id(), seen), def.anchor);
            EXPECT_EQ(1u, range.occurrences.size());
            EXPECT_EQ((Interval{3, 4}), range.interval());
            ASSERT_LT(seen, expected.size());
            EXPECT_EQ(expected[seen].location,
                      def.requirement.fixed_location());
            EXPECT_EQ(expected[seen].type, range.type);
            EXPECT_TRUE(def.requirement.benefits_from_register());
            ++seen;
        }
        EXPECT_EQ(expected.size(), seen);
    }

    namespace
    {
        void check_spill_across_call(const ControlFlowGraph &graph,
                                     const AllocationConstraints &constraints,
                                     InstructionId value, AllocationType type,
                                     InstructionId call)
        {
            ASSERT_FALSE(graph.bytecode_state_order());
            const auto scanned = regalloc::scan_live_ranges(graph, constraints);
            ASSERT_TRUE(scanned);
            const auto &scan = scanned.value().scan;
            ASSERT_TRUE(check_scan(graph, constraints, scan));
            const auto &target = constraints.target();
            const PackedProblem problem =
                check_and_pack(target, scanned.value());
            const auto result =
                assign(target, problem, scanned.value().frequencies);
            ASSERT_TRUE(result);
            const auto &assigned = *result;
            auto [locations, transfers] =
                test::publish_and_check(problem, assigned);
            check_published_occurrences(scan, problem, assigned, locations);

            // With no connections, the entire bundle belongs to this
            // definition.
            ASSERT_TRUE(scan.connections.empty());
            const auto origin = [](const auto &range) {
                return range.occurrences.front().anchor;
            };
            const auto clobber = std::ranges::find(
                scan.live_ranges, Anchor::clobber(call, 0), origin);
            ASSERT_NE(clobber, scan.live_ranges.end());
            const Position p = clobber->occurrences.front().position;
            ASSERT_EQ(late(p), p);
            const auto &bundles = problem.bundles;
            const auto bundle =
                std::ranges::find(bundles, Anchor::result(value), origin);
            ASSERT_NE(bundle, bundles.end());
            ASSERT_EQ(type, bundle->type);
            const BundleId id(static_cast<uint32_t>(bundle - bundles.begin()));

            // Every use requires a register, including an Early call argument
            // when the same value must also survive the Late clobbers.
            for(OccurrenceIndex i = 0; i < bundle->occurrences.size(); ++i)
            {
                EXPECT_TRUE(assigned.location({id, i}).is_register());
            }
            for(SliceId slice: assigned.partition(id).slices)
            {
                const auto &coverage = assigned.coverage(slice);
                if(coverage.start > p || coverage.stop <= p)
                    continue;
                const PhysicalLocation location = assigned.location(slice);
                ASSERT_TRUE(location.is_stack());
                const StackLocation slot = location.stack();
                ASSERT_EQ(StackLocationKind::SpillSlot, slot.kind());
                const auto &bounds = assigned.bounds(slice);
                ASSERT_TRUE(bounds.incoming && bounds.outgoing);
                const auto &stores = transfers.splits.at(*bounds.incoming);
                const auto &loads = transfers.splits.at(*bounds.outgoing);
                EXPECT_TRUE(std::ranges::any_of(stores, [&](const Transfer &t) {
                    return t.type == type && t.destination == location &&
                           t.source.is_register();
                }));
                EXPECT_TRUE(std::ranges::any_of(loads, [&](const Transfer &t) {
                    return t.type == type && t.source == location &&
                           t.destination.is_register();
                }));
                EXPECT_LE(slot.byte_offset(), -8);
                EXPECT_LE(-int64_t(slot.byte_offset()),
                          int64_t(assigned.managed_frame_spill_extent()) *
                              int64_t(sizeof(Value)));
                check_transfer_sequences(
                    graph, RegisterTransferSchedule::attach_transfers(
                               graph, std::move(transfers)));
                return;
            }
            FAIL() << "Live value has no slice across the call clobbers";
        }

        enum class LiveThrough
        {
            Unrelated,
            Argument
        };

        void check_trusted_call_spill(LiveThrough live)
        {
            CompilationSession session{cl::test::compiler_thread()};
            auto builder = GraphBuilder::machine_ssa(session);
            Block *entry = builder.emplace_block();
            const auto argument =
                builder.emplace_parameter<ParameterInstruction>(entry);
            const auto value =
                live == LiveThrough::Argument
                    ? argument
                    : builder.emplace_parameter<ParameterInstruction>(entry);
            std::array args{TaggedValueRef(argument)};
            const auto handler = +[](ThreadState *, Value a) { return a; };
            const auto call =
                builder.emplace_instruction<NoSafepointCallInstruction>(
                    entry, args,
                    NativeCallTarget{erase_trusted_handler_target(handler),
                                     TrustedHandlerEffects::None});
            const auto ret = builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(value));
            const auto &graph = *builder.finalize();

            // The result and clobber exhaust the two-register target at Late.
            using Requirement = cl::jit::LocationRequirement;
            const auto x0 =
                Requirement::fixed(PhysicalLocation::reg(test::gprs[0]));
            const std::vector<Clobber> clobbers{
                {PhysicalLocation::reg(test::gprs[1]),
                 AllocationType::GPR64Raw}};
            const AllocationConstraints constraints(
                test::target,
                {InstructionAllocationConstraints(
                     call,
                     {{call.arguments_operand_index, AccessTiming::Early,
                       Requirement::any_register(RegisterClass::GPR)}},
                     ResultConstraint{AccessTiming::Late, x0}, {}, clobbers),
                 InstructionAllocationConstraints(
                     ret, {{ret.return_value_operand_index, AccessTiming::Early,
                            x0}})});
            check_spill_across_call(graph, constraints, value.id(),
                                    AllocationType::GPR64Tagged, call.id());

            const auto result =
                regalloc::allocate_registers(graph, constraints);
            ASSERT_TRUE(result);
            const auto &[occurrence_assignments, transfer_schedule,
                         reference_maps, layout] = result.value();
            EXPECT_TRUE(reference_maps.empty());
            EXPECT_EQ(1u, layout.spill_slots());
            const auto stores = transfer_schedule.before(call.id());
            const auto loads = transfer_schedule.before(ret.id());
            ASSERT_EQ(1u, stores.size());
            ASSERT_EQ(1u, loads.size());
            const auto slot =
                PhysicalLocation::stack({StackLocationKind::SpillSlot, -8});
            const Transfer store{
                AllocationType::GPR64Tagged,
                occurrence_assignments.at(Anchor::result(value.id())), slot};
            const Transfer load{AllocationType::GPR64Tagged, slot,
                                occurrence_assignments.at(Anchor::operand(
                                    ret.id(), ret.return_value_operand_index))};
            EXPECT_TRUE(std::ranges::find(stores.front().get(), store) !=
                        stores.front().get().end());
            EXPECT_TRUE(std::ranges::find(loads.front().get(), load) !=
                        loads.front().get().end());

            const auto materialized =
                regalloc::allocate_and_materialize(session, graph, constraints);
            ASSERT_TRUE(materialized);
            const RegisterAllocatedCFG &compiled = materialized.value();
            EXPECT_EQ(layout.spill_slots(),
                      compiled.assignments.frame_layout().spill_slots());
            EXPECT_EQ(layout.project(store.source),
                      compiled.assignments.result(value.id()));
            EXPECT_EQ(layout.project(load.destination),
                      compiled.assignments.input(
                          ret, ret.return_value_operand_index));
            const Block *block = compiled.graph->normal_entry_block();
            ASSERT_EQ(4u, block->instruction_ids().size());
            const auto saved =
                block->instruction_at(0).as<RegisterStoreStackInstruction>();
            EXPECT_EQ(store.source.reg(), saved.source());
            EXPECT_EQ(StackOffset(-8), saved.destination());
            EXPECT_EQ(call.id(), block->instruction_at(1).id());
            const auto restored =
                block->instruction_at(2).as<RegisterLoadStackInstruction>();
            EXPECT_EQ(StackOffset(-8), restored.source());
            EXPECT_EQ(load.destination.reg(), restored.destination());
            EXPECT_EQ(ret.id(), block->instruction_at(3).id());
        }
    }  // namespace

    TEST(JitAllocationScanner, SpillsUnrelatedTaggedValueAcrossTrustedCall)
    {
        check_trusted_call_spill(LiveThrough::Unrelated);
    }

    TEST(JitAllocationScanner, SpillsEarlyArgumentAcrossTrustedCall)
    {
        check_trusted_call_spill(LiveThrough::Argument);
    }

    TEST(JitAllocationScanner, SpillsUnboxedValueAcrossTrustedCall)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto p = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto q = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto b = builder.emplace_instruction<UnboxF64Instruction>(
            entry, TaggedValueRef(q));
        std::array args{TaggedValueRef(p)};
        const auto handler =
            +[](ThreadState *, Value argument) { return argument; };
        const auto call =
            builder.emplace_instruction<NoSafepointCallInstruction>(
                entry, args,
                NativeCallTarget{erase_trusted_handler_target(handler),
                                 TrustedHandlerEffects::None});
        const auto sum = builder.emplace_instruction<AddF64Instruction>(
            entry, F64Ref(b), F64Ref(b));
        const auto result =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(sum));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        const auto &graph = *builder.finalize();
        auto constraints = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(constraints);
        check_spill_across_call(graph, constraints.value(), b.id(),
                                AllocationType::SIMD64, call.id());
    }

    TEST(JitAllocationScanner, TemporariesCoverBothPhasesWithoutAResult)
    {
        CompilationSession session{cl::test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(a));
        const auto &graph = *builder.finalize();
        using Requirement = cl::jit::LocationRequirement;
        const PhysicalLocation fixed = PhysicalLocation::reg(test::simds[0]);
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                ret, {}, std::nullopt,
                {TemporaryConstraint(
                     Requirement::any_register(RegisterClass::GPR)),
                 TemporaryConstraint(Requirement::fixed(fixed))})});
        const auto scanned = regalloc::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(check_scan(graph, constraints, scan));
        check_allocation(graph, constraints, scanned.value());
        const auto materialized =
            regalloc::allocate_and_materialize(session, graph, constraints);
        ASSERT_TRUE(materialized);
        EXPECT_EQ(ResolvedLocation::reg(fixed.reg()),
                  materialized.value().assignments.temporary(ret.id(), 1));

        const auto &ranges = scan.live_ranges;
        ASSERT_EQ(3u, ranges.size());
        for(size_t i = 0; i < 2; ++i)
        {
            const LiveRange &range = ranges[i + 1];
            ASSERT_EQ(1u, range.occurrences.size());
            EXPECT_EQ(OccurrenceAnchor::temporary(ret.id(), i),
                      range.occurrences.front().anchor);
            EXPECT_TRUE(
                range.occurrences.front().requirement.benefits_from_register());
            EXPECT_EQ((Interval{2, 4}), range.interval());
        }
        EXPECT_EQ(AllocationType::GPR64Raw, ranges[1].type);
        EXPECT_TRUE(ranges[1].occurrences.front().requirement.kind() ==
                    LocationRequirement::Kind::AnyRegister);
        EXPECT_EQ(AllocationType::SIMD64, ranges[2].type);
        EXPECT_EQ(fixed,
                  ranges[2].occurrences.front().requirement.fixed_location());
    }

    namespace
    {
        enum class ReusedInput
        {
            Dying,
            LiveThrough,
            Repeated
        };

        void check_reused_input(ReusedInput scenario)
        {
            CompilationSession session{cl::test::compiler_thread()};
            auto builder = GraphBuilder::machine_ssa(session);
            Block *entry = builder.emplace_block();
            const auto a =
                builder.emplace_parameter<ParameterInstruction>(entry);
            const auto c =
                scenario == ReusedInput::Repeated
                    ? a
                    : builder.emplace_parameter<ParameterInstruction>(entry);
            const auto op = builder.emplace_instruction<AndSMIInstruction>(
                entry, TaggedValueRef(c), TaggedValueRef(a));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, scenario == ReusedInput::LiveThrough
                           ? TaggedValueRef(a)
                           : TaggedValueRef(op));
            const auto &graph = *builder.finalize();

            // Reuse operand one even when both operands name the same value.
            using Requirement = cl::jit::LocationRequirement;
            const PhysicalLocation fixed = PhysicalLocation::reg(test::gprs[0]);
            const AllocationConstraints constraints(
                test::target,
                {InstructionAllocationConstraints(
                    op, {{0, AccessTiming::Early, Requirement::fixed(fixed)}},
                    ResultConstraint{AccessTiming::Late,
                                     Requirement::same_as_input(1)})});
            const auto scanned = regalloc::scan_live_ranges(graph, constraints);
            ASSERT_TRUE(scanned);
            const LiveRangeScan &scan = scanned.value().scan;
            ASSERT_TRUE(check_scan(graph, constraints, scan));
            check_allocation(graph, constraints, scanned.value());
            ASSERT_EQ(1u, scan.connections.size());
            const Connection &reuse = scan.connections.front();
            const Occurrence &source = scan.occurrence(reuse.source);
            const Occurrence &result = scan.occurrence(reuse.destination);
            EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 1), source.anchor);
            EXPECT_EQ(2u, source.position);
            EXPECT_EQ(OccurrenceAnchor::result(op.id()), result.anchor);
            EXPECT_EQ(3u, result.position);
            EXPECT_TRUE(result.requirement.kind() ==
                        LocationRequirement::Kind::AnyRegister);
            const auto it = std::ranges::find(
                scan.live_ranges, OccurrenceAnchor::result(c.id()),
                [](const LiveRange &range) {
                    return range.occurrences.front().anchor;
                });
            ASSERT_NE(scan.live_ranges.end(), it);
            const auto &other = it->occurrences.back();
            EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 0), other.anchor);
            EXPECT_EQ(3u, other.position);
            EXPECT_EQ(fixed, other.requirement.fixed_location());

            const PackingState state = pack(scan);
            EXPECT_EQ(scenario == ReusedInput::Dying,
                      state.range(reuse.source.range).owner ==
                          state.range(reuse.destination.range).owner);
            const PackedProblem packed = finalize(test::target, scan, state,
                                                  scanned.value().frequencies);
            for(const Bundle &bundle: packed.bundles)
                for(OccurrenceIndex i = 0; i < bundle.occurrences.size(); ++i)
                    if(bundle.occurrences[i].anchor == source.anchor)
                    {
                        const auto connections = bundle.incident(i, i + 1);
                        ASSERT_EQ(1u, connections.size());
                        EXPECT_EQ(result.anchor,
                                  packed.occurrence(connections.front().other)
                                      .anchor);
                        return;
                    }
            FAIL() << "Missing reused operand after packing";
        }
    }  // namespace

    TEST(JitAllocationScanner, MergesDyingReusedInput)
    {
        check_reused_input(ReusedInput::Dying);
    }

    TEST(JitAllocationScanner, KeepsLiveThroughReusedInputSeparate)
    {
        check_reused_input(ReusedInput::LiveThrough);
    }

    TEST(JitAllocationScanner, ConnectsOnlyTheReusedOccurrenceOfARepeatedInput)
    {
        check_reused_input(ReusedInput::Repeated);
    }
}  // namespace cl::jit::regalloc
