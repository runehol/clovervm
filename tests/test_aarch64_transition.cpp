#include "jit/aarch64_transition.h"

#include "builtin_types/float.h"
#include "jit/aarch64_allocation_constraints.h"
#include "jit/aarch64_backend.h"
#include "jit/aarch64_cfg_emitter.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/emission_assignments.h"
#include "jit/graph_builder.h"
#include "jit/jit_compiler.h"
#include "jit/regalloc/allocator.h"
#include "jit/transition_executor.h"
#include "jit/transition_program_emitter.h"
#include "jit_assignment_test_support.h"
#include "jit_code_cache_test_support.h"
#include "object_model/validity_cell.h"
#include "runtime/machine_address_internal.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using test_support::CacheAndPlatform;
        using test_support::HandAssignedLocations;

        AArch64RuntimeTargets side_exit_targets(MachineAddress thunk)
        {
            const MachineAddress unused = MachineAddress::null();
            return {thunk, {unused, unused, unused}, unused};
        }

        constexpr PhysicalRegister x(uint8_t number)
        {
            return PhysicalRegister(RegisterClass::GPR, number);
        }

        constexpr PhysicalRegister d(uint8_t number)
        {
            return PhysicalRegister(RegisterClass::SIMD, number);
        }

        uint64_t word_for(Value value)
        {
            static_assert(sizeof(value) == sizeof(uint64_t));
            uint64_t result;
            std::memcpy(&result, &value, sizeof(result));
            return result;
        }

        void write_transition_input(TransitionLocation location, uint64_t value,
                                    std::span<uint64_t> register_file,
                                    Value *frame_pointer)
        {
            switch(location.area())
            {
                case TransitionLocationArea::RegisterFile:
                    register_file[static_cast<size_t>(location.offset())] =
                        value;
                    return;
                case TransitionLocationArea::Stack:
                    std::memcpy(frame_pointer + location.offset(), &value,
                                sizeof(value));
                    return;
                case TransitionLocationArea::Scratch:
                    break;
            }
            FAIL() << "allocator input unexpectedly mapped to scratch";
        }

        void unused_side_exit_thunk() {}
    }  // namespace

    TEST(AArch64Transition, RecoveryPlacesTheEntireVectorBelowTheCompiledRecord)
    {
        struct Counts
        {
            uint32_t arity;
            uint32_t registers;
            uint32_t stack;
            uint32_t adjustment;
        };
        constexpr Counts cases[] = {{0, 0, 0, 0}, {1, 1, 0, 2},  {3, 3, 0, 4},
                                    {5, 5, 0, 6}, {7, 7, 0, 8},  {8, 8, 0, 8},
                                    {9, 8, 1, 8}, {10, 8, 2, 8}, {11, 8, 3, 8}};
        for(auto [arity, registers, stack, adjustment]: cases)
        {
            SCOPED_TRACE(arity);
            EXPECT_EQ(registers, aarch64_register_parameter_count(arity));
            EXPECT_EQ(stack, aarch64_stack_parameter_count(arity));
            EXPECT_EQ(adjustment, aarch64_entry_stack_adjustment_slots(arity));
        }

        const int32_t delta = aarch64_recovery_delta_slots(11);
        EXPECT_EQ(14, delta);
        auto recovered = [](int32_t slot) {
            return aarch64_transition_location(
                ResolvedLocation::stack(
                    StackOffset(slot * int32_t(sizeof(Value)))),
                delta);
        };
        // The deepest overlapping spills must be read before linking.
        EXPECT_EQ(TransitionLocation::stack(FrameHeaderPreviousFpOffset),
                  recovered(-14));
        EXPECT_EQ(TransitionLocation::stack(FrameHeaderCompiledReturnPcOffset),
                  recovered(-13));
        EXPECT_EQ(TransitionLocation::stack(14), recovered(0));
        EXPECT_EQ(TransitionLocation::stack(16), recovered(2));
    }

    TEST(AArch64Transition, MapsResolvedLocationsIntoSavedState)
    {
        EXPECT_EQ(TransitionLocation::register_file(0),
                  aarch64_transition_location(ResolvedLocation::reg(x(0))));
        EXPECT_EQ(TransitionLocation::register_file(30),
                  aarch64_transition_location(ResolvedLocation::reg(x(30))));
        EXPECT_EQ(TransitionLocation::register_file(32),
                  aarch64_transition_location(ResolvedLocation::reg(d(0))));
        EXPECT_EQ(TransitionLocation::register_file(63),
                  aarch64_transition_location(ResolvedLocation::reg(d(31))));
        EXPECT_EQ(TransitionLocation::stack(-17),
                  aarch64_transition_location(
                      ResolvedLocation::stack(StackOffset(-136))));
        EXPECT_EQ(TransitionLocation::stack(23),
                  aarch64_transition_location(
                      ResolvedLocation::stack(StackOffset(184))));
        // The same spill can overlap a recovered machine link or move
        // farther below the target frame, depending on the FP delta.
        auto spill = ResolvedLocation::stack(StackOffset(-8));
        EXPECT_EQ(TransitionLocation::stack(1),
                  aarch64_transition_location(spill, 2));
        EXPECT_EQ(TransitionLocation::stack(-3),
                  aarch64_transition_location(spill, -2));
        EXPECT_DEATH((void)aarch64_transition_location(
                         ResolvedLocation::stack(StackOffset(8 * 32767)), 2),
                     "invalid JIT transition stack displacement");
        for(int32_t bytes: {4, 8 * 32768, -8 * 32769})
        {
            EXPECT_DEATH((void)aarch64_transition_location(
                             ResolvedLocation::stack(StackOffset(bytes))),
                         "invalid JIT transition stack displacement");
        }
        EXPECT_EQ(64u, AArch64TransitionRegisterSlotCount);
    }

    TEST(AArch64Transition, DistinguishesNoExitsFromAnExitWithoutArguments)
    {
        CompilationSession session{test::compiler_thread()};
        const EffectiveAssignments assignments({}, {}, FrameLayout(0, 0, 0));
        auto plain = GraphBuilder::machine(session, {});
        auto *entry = plain.emplace_block();
        auto value = plain.emplace_parameter<ParameterInstruction>(entry);
        plain.emplace_instruction<BareReturnInstruction>(entry,
                                                         TaggedValueRef(value));
        const SideExitBindings empty =
            build_aarch64_side_exit_bindings(*plain.finalize(), assignments);
        EXPECT_TRUE(empty.bindings().empty());

        auto builder = GraphBuilder::machine(session, {});
        std::span<const ProgramValueRef> none;
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            none, BytecodePCOffset{0});
        std::array body{exit.id()};
        auto region = builder.make_side_exit_region({}, body)->id();
        auto *source = builder.emplace_block();
        auto *target = builder.emplace_block();
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            source, builder.make_block_edge(source, target));
        auto resume = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(target, none, region);
        const SideExitBindings table =
            build_aarch64_side_exit_bindings(*builder.finalize(), assignments);
        ASSERT_EQ(1u, table.bindings().size());
        EXPECT_EQ((SideExitBinding{region, {}}),
                  table[table.binding_for(resume.id())]);
    }

    TEST(AArch64Transition, InternsOrderedRecoveryLocationsAcrossExitOwners)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation(vm.thread());
        auto *validity = vm.thread()->make_internal_raw<ValidityCell>(
            ValidityCellDependencyMutability::Mutable);
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        auto *entry = builder.emplace_block();
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        auto make_region = [&] {
            auto p = builder.make_instruction<ParameterInstruction>();
            auto q = builder.make_instruction<ParameterInstruction>();
            std::array args{ProgramValueRef(p), ProgramValueRef(q)};
            auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
                args, BytecodePCOffset{7});
            std::array parameters{p.id(), q.id()};
            std::array body{exit.id()};
            return builder.make_side_exit_region(parameters, body)->id();
        };
        auto region = make_region();
        auto other = make_region();
        std::array ab{ProgramValueRef(a), ProgramValueRef(b)};
        std::array ba{ProgramValueRef(b), ProgramValueRef(a)};
        std::array aa{ProgramValueRef(a), ProgramValueRef(a)};
        auto tag =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(a), ab, TaggedValueClass::smi(), region);
        // The forwarding guard defines another name for the same location.
        std::array forwarded{ProgramValueRef(tag), ProgramValueRef(b)};
        auto add = builder.emplace_instruction<AddSMIWithSideExitInstruction>(
            entry, TaggedValueRef(b), TaggedValueRef(tag), forwarded, region);
        auto sub = builder.emplace_instruction<SubSMIWithSideExitInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(b), ba, region);
        auto mul = builder.emplace_instruction<MulSMIWithSideExitInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(b), aa, region);
        auto cell =
            builder
                .emplace_instruction<ValidityCellGuardWithSideExitInstruction>(
                    entry, TaggedValueRef(a), ab, validity, other);
        auto matching = vm.vm().get_or_create_interned_string_value(L"shape");
        auto shape = builder.emplace_instruction<
            PointerAndShapeGuardWithSideExitInstruction>(
            entry, TaggedValueRef(b), ba, matching.extract()->get_shape(),
            region);
        auto shape_only =
            builder.emplace_instruction<ShapeOnlyGuardWithSideExitInstruction>(
                entry, TaggedValueRef(b), ab, matching.extract()->get_shape(),
                region);
        auto resume = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(entry, ab, region);
        auto *graph = builder.finalize();

        HandAssignedLocations locations;
        locations.assign_result(a.id(), PhysicalLocation::reg(x(3)));
        locations.assign_result(tag.id(), PhysicalLocation::reg(x(3)));
        locations.assign_result(
            b.id(),
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -56}));
        const EffectiveAssignments assigned =
            std::move(locations).finish(*graph, FrameLayout(0, 7, 0));
        const SideExitBindings table =
            build_aarch64_side_exit_bindings(*graph, assigned);
        const auto reg = TransitionLocation::register_file(3);
        const auto slot = TransitionLocation::stack(-7);
        ASSERT_EQ(4u, table.bindings().size());
        EXPECT_EQ((SideExitBinding{region, {reg, slot}}),
                  table[SideExitBindingId(0)]);
        EXPECT_EQ((SideExitBinding{region, {slot, reg}}),
                  table[SideExitBindingId(1)]);
        EXPECT_EQ((SideExitBinding{region, {reg, reg}}),
                  table[SideExitBindingId(2)]);
        EXPECT_EQ((SideExitBinding{other, {reg, slot}}),
                  table[SideExitBindingId(3)]);
        EXPECT_EQ(SideExitBindingId(0), table.binding_for(tag.id()));
        EXPECT_EQ(SideExitBindingId(0), table.binding_for(add.id()));
        EXPECT_EQ(SideExitBindingId(1), table.binding_for(sub.id()));
        EXPECT_EQ(SideExitBindingId(2), table.binding_for(mul.id()));
        EXPECT_EQ(SideExitBindingId(3), table.binding_for(cell.id()));
        EXPECT_EQ(SideExitBindingId(1), table.binding_for(shape.id()));
        EXPECT_EQ(SideExitBindingId(0), table.binding_for(shape_only.id()));
        EXPECT_EQ(SideExitBindingId(0), table.binding_for(resume.id()));
    }

    TEST(AArch64Transition, SharesExitsAndFusesGuardsByResolvedBinding)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 2;
        BytecodeStateOrder state_order(*code_object);

        enum class Change
        {
            ForwardedName,
            CheckedClass,
            RecoveryLocation,
            Region,
        };
        auto check = [&](Change change, size_t slab_size) {
            SCOPED_TRACE(static_cast<int>(change));
            SCOPED_TRACE(slab_size);
            CompilationSession session{test::compiler_thread()};
            auto builder = GraphBuilder::machine(session, {});
            builder.set_bytecode_state_order(state_order);
            Block *entry = builder.emplace_block();
            auto lhs = builder.emplace_parameter<ParameterInstruction>(entry);
            auto rhs = builder.emplace_parameter<ParameterInstruction>(entry);
            auto make_region = [&](BytecodePCOffset offset) {
                auto parameter =
                    builder.make_instruction<ParameterInstruction>();
                std::vector<ProgramValueRef> captured(
                    state_order.size(), ProgramValueRef(parameter));
                auto empty = builder.make_instruction<NotPresentInstruction>();
                captured.resize(state_order.snapshot_size(),
                                ProgramValueRef(empty));
                auto exit =
                    builder.make_instruction<ExitToInterpreterInstruction>(
                        captured, offset);
                std::array parameters{parameter.id()};
                std::array instructions{empty.id(), exit.id()};
                return builder.make_side_exit_region(parameters, instructions)
                    ->id();
            };
            SideExitRegionId first_region = make_region(BytecodePCOffset{31});
            SideExitRegionId second_region =
                change == Change::Region ? make_region(BytecodePCOffset{17})
                                         : first_region;

            std::array first_args{ProgramValueRef(lhs)};
            auto first =
                builder
                    .emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                        entry, TaggedValueRef(lhs), first_args,
                        TaggedValueClass::smi(), first_region);
            // The first guard forwards lhs in x0. The second check reads x1.
            std::array second_args{change == Change::RecoveryLocation
                                       ? ProgramValueRef(rhs)
                                       : ProgramValueRef(first)};
            auto second =
                builder
                    .emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                        entry, TaggedValueRef(rhs), second_args,
                        change == Change::CheckedClass
                            ? TaggedValueClass::any_inline()
                            : TaggedValueClass::smi(),
                        second_region);
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(first));
            ControlFlowGraph *graph = builder.finalize();
            HandAssignedLocations occurrences;
            occurrences.assign_result(lhs.id(), PhysicalLocation::reg(x(0)));
            occurrences.assign_result(first.id(), PhysicalLocation::reg(x(0)));
            occurrences.assign_result(rhs.id(), PhysicalLocation::reg(x(1)));
            occurrences.assign_result(second.id(), PhysicalLocation::reg(x(1)));
            const EffectiveAssignments locations =
                std::move(occurrences).finish(*graph);

            CacheAndPlatform fixture(16, slab_size);
            MachineAddress thunk =
                cl::detail::MachineAddressAccess::from_pointer(
                    reinterpret_cast<const void *>(&unused_side_exit_thunk));
            Result<PublishedCode, JitCodeError> emission =
                emit_aarch64_from_cfg(*graph, locations, *fixture.cache,
                                      side_exit_targets(thunk));
            ASSERT_TRUE(emission);
            const PublishedCode &code = emission.value();

            // Check the programs independently of the emitter's binding table.
            std::vector<TransitionInstruction> expected =
                emit_side_exit_transition_program(
                    *graph->storage(), state_order,
                    {first_region, {TransitionLocation::register_file(0)}});
            const uint32_t extent =
                4 + code_object->get_interpreter_below_fp_slots();
            expected.front().set_frame_adjustments(4, extent);
            const bool separate_exits =
                change == Change::RecoveryLocation || change == Change::Region;
            if(separate_exits)
            {
                TransitionLocation source = TransitionLocation::register_file(
                    change == Change::RecoveryLocation ? 1 : 0);
                std::vector<TransitionInstruction> other =
                    emit_side_exit_transition_program(
                        *graph->storage(), state_order,
                        {second_region, {source}});
                other.front().set_frame_adjustments(4, extent);
                expected.insert(expected.end(), other.begin(), other.end());
            }
            EXPECT_TRUE(std::ranges::equal(code.constant_pool(),
                                           std::as_bytes(std::span(expected))));

            const test_support::FakePlatformCodeSlab &slab =
                *fixture.platform->last_slab;
            const auto *bytes = static_cast<const std::byte *>(
                slab.write_pointer_at(slab.committed_code_offset));
            std::vector<size_t> targets;
            std::vector<size_t> exits;
            // Near pools use ADR and the far retry uses ADRP, both into x16.
            uint32_t address_opcode = slab_size > CodeCache::DefaultSlabSize
                                          ? 0x90000010u
                                          : 0x10000010u;
            for(size_t offset = 0; offset < code.encoded_code_size();
                offset += sizeof(uint32_t))
            {
                uint32_t word;
                std::memcpy(&word, bytes + offset, sizeof(word));
                if((word & 0xff000010u) == 0x54000000u)  // b.cond
                {
                    // All exit labels follow the body, so the displacement is
                    // positive.
                    targets.push_back(offset + ((word >> 5) & 0x7ffffu) * 4);
                }
                if((word & 0x9f00001fu) == address_opcode)
                {
                    exits.push_back(offset);
                }
            }
            ASSERT_EQ(separate_exits ? 2u : 1u, exits.size());
            ASSERT_EQ(change == Change::ForwardedName ? 1u : 2u,
                      targets.size());
            // The first instruction in each cold block addresses its program.
            EXPECT_EQ(separate_exits, targets.front() != targets.back());
            EXPECT_EQ(targets.front(), exits.front());
            EXPECT_EQ(targets.back(), exits.back());
            if(separate_exits)
                EXPECT_GT(targets.back(), exits.front());
        };
        check(Change::ForwardedName, CodeCache::DefaultSlabSize);
        check(Change::CheckedClass, CodeCache::DefaultSlabSize);
        check(Change::RecoveryLocation, CodeCache::DefaultSlabSize);
        check(Change::Region, CodeCache::DefaultSlabSize);
        check(Change::RecoveryLocation, 2 * CodeCache::DefaultSlabSize);
    }

    TEST(AArch64Transition, MachineRecoveryReadsTheExitOccurrence)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;
        BytecodeStateOrder state_order(*code_object);
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        auto argument = builder.emplace_parameter<ParameterInstruction>(entry);
        auto parameter = builder.make_instruction<ParameterInstruction>();
        std::vector<ProgramValueRef> captured(state_order.size(),
                                              ProgramValueRef(parameter));
        auto empty = builder.make_instruction<NotPresentInstruction>();
        captured.resize(state_order.snapshot_size(), ProgramValueRef(empty));
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            captured, BytecodePCOffset{0});
        std::array params{parameter.id()};
        std::array body{empty.id(), exit.id()};
        SideExitRegionId region =
            builder.make_side_exit_region(params, body)->id();
        std::array args{ProgramValueRef(argument)};
        auto owner = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(entry, args, region);
        ControlFlowGraph *graph = builder.finalize();

        auto platform = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(platform);
        AllocationConstraints constraints(
            platform.value().target(),
            {{argument,
              {},
              ResultConstraint{
                  AccessTiming::Late,
                  LocationRequirement::fixed(PhysicalLocation::reg(x(0)))}},
             {owner,
              {{owner.side_exit_arguments_operand_index, AccessTiming::Late,
                LocationRequirement::fixed(PhysicalLocation::reg(x(1)))}}}});
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        ASSERT_EQ(ResolvedLocation::reg(x(0)),
                  assignments.result(argument.id()));
        ASSERT_EQ(
            ResolvedLocation::reg(x(1)),
            assignments.input(owner, owner.side_exit_arguments_operand_index));

        CacheAndPlatform fixture(16);
        MachineAddress thunk = cl::detail::MachineAddressAccess::from_pointer(
            reinterpret_cast<const void *>(&unused_side_exit_thunk));
        Result<PublishedCode, JitCodeError> emission =
            emit_aarch64_from_cfg(*output.graph, assignments, *fixture.cache,
                                  side_exit_targets(thunk));
        ASSERT_TRUE(emission);
        std::span<const std::byte> bytes = emission.value().constant_pool();
        ASSERT_GE(bytes.size(), sizeof(TransitionInstruction));
        const TransitionInstruction *program =
            reinterpret_cast<const TransitionInstruction *>(bytes.data());
        TransitionExecutionContext &execution =
            vm.thread()->transition_execution_context();
        execution.register_file()[0] = word_for(Value::from_smi(12));
        execution.register_file()[1] = word_for(Value::from_smi(73));
        std::array<Value, 64> stack{};
        Value result = cl_execute_transition_program(vm.thread(), program,
                                                     stack.data() + 32);
        EXPECT_EQ(Value::from_smi(73), result);
    }

    TEST(AArch64Transition, MachineRecoveryBoxesSpilledF64)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"pass\n");
        BytecodeStateOrder state_order(*code_object);
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        constexpr double expected = 3.25;
        auto value = builder.emplace_instruction<ConstF64Instruction>(
            entry, std::bit_cast<uint64_t>(expected));

        auto parameter = builder.make_instruction<ParameterF64Instruction>();
        auto box =
            builder.make_instruction<BoxF64Instruction>(F64Ref(parameter));
        std::vector<ProgramValueRef> captured(state_order.size(),
                                              ProgramValueRef(box));
        auto empty = builder.make_instruction<NotPresentInstruction>();
        captured.resize(state_order.snapshot_size(), ProgramValueRef(empty));
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            captured, BytecodePCOffset{0});
        std::array params{parameter.id()};
        std::array body{box.id(), empty.id(), exit.id()};
        SideExitRegionId region =
            builder.make_side_exit_region(params, body)->id();
        std::array args{ProgramValueRef(value)};
        auto owner = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(entry, args, region);
        ControlFlowGraph *graph = builder.finalize();

        // Reserve every SIMD register at Late so the exit must read a real
        // spill slot, independently of the definition's register.
        auto platform = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(platform);
        const AllocationTarget target = platform.value().target();
        std::vector<Clobber> clobbers;
        for(PhysicalRegister reg:
            target.register_class(RegisterClass::SIMD).allocation_order())
            clobbers.push_back(
                {PhysicalLocation::reg(reg), AllocationType::SIMD64});
        const AllocationConstraints constraints(
            target,
            {{owner,
              {{owner.side_exit_arguments_operand_index, AccessTiming::Late,
                LocationRequirement::any_location()}},
              std::nullopt,
              {},
              std::move(clobbers)}});
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        ResolvedLocation definition = assignments.result(value.id());
        ResolvedLocation source =
            assignments.input(owner, owner.side_exit_arguments_operand_index);
        ASSERT_TRUE(definition.is_register());
        ASSERT_EQ(RegisterClass::SIMD, definition.reg().register_class());
        ASSERT_EQ(1u, assignments.frame_layout().spill_slots());
        constexpr int16_t spill_offset = -1;
        ASSERT_TRUE(source.is_stack());
        EXPECT_EQ(spill_offset * 8, source.stack().byte_offset());
        const Block *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(3u, rebuilt->instructions().size());
        ASSERT_EQ(InstructionKind::RegisterStoreStack,
                  rebuilt->instruction_at(1).kind());
        RegisterStoreStackInstruction store =
            rebuilt->instruction_at(1).as<RegisterStoreStackInstruction>();
        EXPECT_EQ(definition.reg(), store.source());
        EXPECT_EQ(spill_offset * 8, store.destination().byte_offset());

        const SideExitBindings bindings =
            build_aarch64_side_exit_bindings(*output.graph, assignments);
        const SideExitBinding &binding =
            bindings[bindings.binding_for(owner.id())];
        std::vector<TransitionInstruction> program =
            emit_side_exit_transition_program(*output.graph->storage(),
                                              state_order, binding);
        ASSERT_GE(program.size(), 3u);
        ASSERT_EQ(TransitionInstructionKind::BoxF64, program[1].kind());
        ASSERT_EQ(TransitionLocation::stack(spill_offset),
                  program[1].box_f64_source());

        TransitionExecutionContext &execution =
            vm.thread()->transition_execution_context();
        std::array<Value, 64> stack{};
        Value *fp = stack.data() + 32;
        write_transition_input(aarch64_transition_location(definition),
                               std::bit_cast<uint64_t>(99.0),
                               execution.register_file(), fp);
        write_transition_input(TransitionLocation::stack(spill_offset),
                               std::bit_cast<uint64_t>(expected),
                               execution.register_file(), fp);
        Value result =
            cl_execute_transition_program(vm.thread(), program.data(), fp);
        ASSERT_TRUE(has_native_layout<Float>(result));
        EXPECT_DOUBLE_EQ(expected, native_cast<Float>(result)->value());
    }

    TEST(AArch64Transition,
         EmitsAndExecutesSnapshotAfterAArch64RegisterAllocation)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;
        code_object->n_locals = 0;
        code_object->n_temporaries = 0;
        BytecodeStateOrder state_order(*code_object);

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        ParameterInstruction argument =
            builder.emplace_parameter<ParameterInstruction>(entry);

        std::vector<ProgramValueRef> captured(state_order.size(),
                                              ProgramValueRef(argument));
        auto empty = builder.emplace_instruction<NotPresentInstruction>(entry);
        captured.resize(state_order.snapshot_size(), ProgramValueRef(empty));
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{0});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();

        auto allocation = lower_to_aarch64_machine_ir(session, *graph, {});
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        const Block *rebuilt = output.graph->normal_entry_block();
        ResumeInInterpreterWithSideExitInstruction owner =
            rebuilt->instruction_at(rebuilt->instructions().size() - 1)
                .as<ResumeInInterpreterWithSideExitInstruction>();

        std::vector<TransitionLocation> input_locations;
        ProgramValueRefRange arguments = owner.side_exit_arguments();
        for(size_t index = 0; index < arguments.size(); ++index)
        {
            input_locations.push_back(
                aarch64_transition_location(assignments.input(
                    owner, owner.side_exit_arguments_operand_index + index)));
        }

        CacheAndPlatform fixture(16);
        MachineAddress side_exit_thunk =
            cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&unused_side_exit_thunk));
        auto emission =
            emit_aarch64_from_cfg(*output.graph, assignments, *fixture.cache,
                                  side_exit_targets(side_exit_thunk));
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();
        std::span<const std::byte> program_bytes = code.constant_pool();
        ASSERT_EQ(0u, program_bytes.size() % sizeof(TransitionInstruction));
        std::span<const TransitionInstruction> program(
            reinterpret_cast<const TransitionInstruction *>(
                program_bytes.data()),
            program_bytes.size() / sizeof(TransitionInstruction));

        std::array<uint64_t, AArch64TransitionRegisterSlotCount>
            register_file{};
        std::array<Value, 64> stack{};
        Value *frame_pointer = stack.data() + 32;
        Value expected_value = Value::from_smi(73);
        for(size_t index = 0; index < arguments.size(); ++index)
        {
            InstructionId input = arguments[index].instruction_id();
            ASSERT_EQ(argument.id(), input);
            uint64_t word = word_for(expected_value);
            write_transition_input(input_locations[index], word, register_file,
                                   frame_pointer);
        }

        TransitionExecutionContext &execution_context =
            vm.thread()->transition_execution_context();
        std::ranges::copy(register_file,
                          execution_context.register_file().begin());
        Value result = cl_execute_transition_program(
            vm.thread(), program.data(), frame_pointer);

        EXPECT_EQ(expected_value, result);
        EXPECT_EQ(
            code_object,
            frame_pointer[FrameHeaderCodeObjectOffset].get_ptr<CodeObject>());
        EXPECT_EQ(code_object->code.data(),
                  decode_frame_payload_ptr<const uint8_t *>(
                      frame_pointer[FrameHeaderSavedPcOffset]));
        EXPECT_EQ(expected_value, frame_pointer[parameter_register(0)]);
    }

}  // namespace cl::jit
