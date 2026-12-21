#include "jit/aarch64_transition.h"

#include "jit/aarch64_allocation_constraints.h"
#include "jit/aarch64_cfg_emitter.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/emission_assignments.h"
#include "jit/graph_builder.h"
#include "jit/machine_address_internal.h"
#include "jit/register_allocator.h"
#include "jit/side_exit_lowering.h"
#include "jit/transition_executor.h"
#include "jit_code_cache_test_support.h"
#include "object_model/validity_cell.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using test_support::CacheAndPlatform;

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

    TEST(AArch64Transition, MapsPhysicalLocationsIntoSavedState)
    {
        EXPECT_EQ(TransitionLocation::register_file(0),
                  aarch64_transition_location(PhysicalLocation::reg(x(0))));
        EXPECT_EQ(TransitionLocation::register_file(30),
                  aarch64_transition_location(PhysicalLocation::reg(x(30))));
        EXPECT_EQ(TransitionLocation::register_file(32),
                  aarch64_transition_location(PhysicalLocation::reg(d(0))));
        EXPECT_EQ(TransitionLocation::register_file(63),
                  aarch64_transition_location(PhysicalLocation::reg(d(31))));
        EXPECT_EQ(TransitionLocation::stack(-17),
                  aarch64_transition_location(PhysicalLocation::stack(
                      StackLocation(StackLocationKind::SpillSlot, -17))));
        EXPECT_EQ(
            TransitionLocation::stack(23),
            aarch64_transition_location(PhysicalLocation::stack(
                StackLocation(StackLocationKind::IncomingParameter, 23))));
        EXPECT_EQ(64u, AArch64TransitionRegisterSlotCount);
    }

    TEST(AArch64Transition, DistinguishesNoExitsFromAnExitWithoutArguments)
    {
        CompilationSession session{test::compiler_thread()};
        auto locations = LocationAssignmentsBuilder{}.finalize();
        LegacyAssignments assignments(locations);
        GraphBuilder plain(session, IRLevel::MachineSSA);
        auto *entry = plain.emplace_block();
        auto value = plain.emplace_parameter<ParameterInstruction>(entry);
        plain.emplace_instruction<BareReturnInstruction>(entry,
                                                         TaggedValueRef(value));
        auto empty =
            build_aarch64_side_exit_bindings(*plain.finalize(), assignments);
        EXPECT_TRUE(empty.bindings().empty());

        GraphBuilder builder(session, IRLevel::MachineSSA);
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
        auto table =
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
        GraphBuilder builder(session, IRLevel::MachineSSA);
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

        LocationAssignmentsBuilder locations;
        locations.assign(a.id(), PhysicalLocation::reg(x(3)));
        locations.assign(tag.id(), PhysicalLocation::reg(x(3)));
        locations.assign(b.id(), PhysicalLocation::stack(
                                     {StackLocationKind::SpillSlot, -7}));
        auto legacy = std::move(locations).finalize();
        auto table =
            build_aarch64_side_exit_bindings(*graph, LegacyAssignments(legacy));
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

    TEST(AArch64Transition, DeduplicatesSideExitBindingsDuringAArch64Emission)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;
        code_object->n_locals = 0;
        code_object->n_temporaries = 0;
        BytecodeStateOrder state_order(*code_object);

        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        ParameterInstruction argument =
            builder.emplace_parameter<ParameterInstruction>(entry);

        ParameterInstruction region_parameter =
            builder.make_instruction<ParameterInstruction>();
        std::vector<ProgramValueRef> captured(
            state_order.size(), ProgramValueRef(region_parameter));
        ExitToInterpreterInstruction exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                captured, BytecodePCOffset{31});
        std::array<InstructionId, 1> parameter_ids = {region_parameter.id()};
        std::array<InstructionId, 1> instructions = {exit.id()};
        SideExitRegionId region =
            builder.make_side_exit_region(parameter_ids, instructions)->id();

        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(argument)};
        InlineTagGuardWithSideExitInstruction first_guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(argument), arguments,
                TaggedValueClass::smi(), region);
        InlineTagGuardWithSideExitInstruction second_guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(argument), arguments,
                TaggedValueClass::smi(), region);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(argument));
        ControlFlowGraph *graph = builder.finalize();

        LocationAssignmentsBuilder assignment_builder;
        assignment_builder.assign(ProgramValueRef(argument),
                                  PhysicalLocation::reg(x(0)));
        assignment_builder.assign(ProgramValueRef(first_guard),
                                  PhysicalLocation::reg(x(1)));
        assignment_builder.assign(ProgramValueRef(second_guard),
                                  PhysicalLocation::reg(x(2)));
        LocationAssignments locations =
            std::move(assignment_builder).finalize();

        std::vector<TransitionInstruction> expected_program =
            emit_aarch64_bound_side_exit_transition_program(
                *graph->storage(), *graph->bytecode_state_order(),
                make_legacy_side_exit_binding(first_guard), locations);

        CacheAndPlatform fixture(16);
        MachineAddress side_exit_thunk =
            detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&unused_side_exit_thunk));
        auto emission = emit_aarch64_from_cfg(*graph, locations, *fixture.cache,
                                              side_exit_thunk);
        ASSERT_TRUE(emission);
        PublishedCode code = std::move(emission).value();

        EXPECT_EQ(expected_program.size() * sizeof(TransitionInstruction),
                  code.constant_pool().size());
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
        GraphBuilder builder(session, IRLevel::Core);
        builder.set_bytecode_state_order(state_order);
        Block *entry = builder.emplace_block();
        ParameterInstruction argument =
            builder.emplace_parameter<ParameterInstruction>(entry);

        std::vector<ProgramValueRef> captured(state_order.size(),
                                              ProgramValueRef(argument));
        captured[BytecodeStateOrder::AccumulatorPosition] =
            ProgramValueRef(argument);
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{0});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();

        SunkInstructionIds sunk = select_side_exit_sunk_instructions(*graph);
        auto lowering = lower_side_exits(session, *graph, sunk);
        ASSERT_TRUE(lowering);

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        auto allocation = allocate_registers(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        LocationAssignments locations =
            std::move(allocation).value().take_locations();

        ResumeInInterpreterWithSideExitInstruction owner =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ResumeInInterpreterWithSideExitInstruction>();

        std::vector<TransitionLocation> input_locations;
        ProgramValueRefRange arguments = owner.side_exit_arguments();
        for(size_t index = 0; index < arguments.size(); ++index)
        {
            input_locations.push_back(aarch64_transition_location(
                locations.location_for(arguments[index])));
        }

        CacheAndPlatform fixture(16);
        MachineAddress side_exit_thunk =
            detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(&unused_side_exit_thunk));
        auto emission = emit_aarch64_from_cfg(*graph, locations, *fixture.cache,
                                              side_exit_thunk);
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
        const InterpreterResumeState *resume = cl_execute_transition_program(
            vm.thread(), program.data(), frame_pointer);

        EXPECT_EQ(expected_value, resume->accumulator);
        EXPECT_EQ(code_object, resume->code_object);
        EXPECT_EQ(code_object->code.data(), resume->pc);
        for(size_t position = BytecodeStateOrder::FirstFramePosition;
            position < state_order.size(); ++position)
        {
            EXPECT_EQ(expected_value,
                      frame_pointer[state_order.frame_offset_at(position)]);
        }
    }

}  // namespace cl::jit
