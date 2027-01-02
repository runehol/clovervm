#include "jit/transition_program_emitter.h"

#include "builtin_types/float.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit/side_exit_region.h"
#include "jit/transition_executor.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        uint64_t word_for(Value value)
        {
            static_assert(sizeof(value) == sizeof(uint64_t));
            uint64_t result;
            std::memcpy(&result, &value, sizeof(result));
            return result;
        }

        struct EmitterFixture
        {
            EmitterFixture() : builder(GraphBuilder::core(session))
            {
                ThreadState::ActivationScope activation(context.thread());
                auto &vm = context.vm();
                Scope *scope = vm.make_immortal_internal_raw<Scope>(
                    context.thread(), nullptr);
                CodeObjectBuilder code(
                    &vm, nullptr, vm.global_builtins_module(), scope,
                    vm.get_or_create_interned_string_value(L"<transition>"));
                code.configure_positional_function(0);
                scope->register_slot_index_for_write(
                    context.thread(),
                    interned_string(context.thread(), L"left"));
                scope->register_slot_index_for_write(
                    context.thread(),
                    interned_string(context.thread(), L"right"));
                {
                    CodeObjectBuilder::TemporaryReg temporary(code, 1);
                }
                code_object = code.finalize().value();
                state_order =
                    std::make_unique<BytecodeStateOrder>(*code_object);

                std::vector<ProgramValueRef> captured;
                std::vector<InstructionId> parameter_ids;
                for(size_t i = 0; i < state_order->size(); ++i)
                {
                    auto parameter =
                        builder.make_instruction<ParameterInstruction>();
                    captured.emplace_back(parameter);
                    parameter_ids.push_back(parameter.id());
                }
                auto empty = builder.make_instruction<NotPresentInstruction>();
                captured.resize(state_order->snapshot_size(),
                                ProgramValueRef(empty));
                auto exit =
                    builder.make_instruction<ExitToInterpreterInstruction>(
                        captured, BytecodePCOffset{0});
                std::array instructions = {empty.id(), exit.id()};
                region =
                    builder.make_side_exit_region(parameter_ids, instructions);
            }

            test::VmTestContext context;
            CodeObject *code_object = nullptr;
            std::unique_ptr<BytecodeStateOrder> state_order;
            CompilationSession session{test::compiler_thread()};
            GraphBuilder builder;
            const SideExitRegion *region;
        };

        struct ExecutionStorage
        {
            std::array<Value, 64> stack{};
            Value *frame_pointer = stack.data() + 32;
        };
    }  // namespace

    TEST(TransitionProgramEmitter, PublishesSnapshotStateWithoutMoveScratch)
    {
        EmitterFixture fixture;
        ExecutionStorage execution;
        std::vector<uint64_t> register_file(fixture.state_order->size());
        std::vector<TransitionLocation> input_locations;
        input_locations.reserve(fixture.state_order->size());

        Value accumulator = Value::from_smi(101);
        register_file[BytecodeStateOrder::AccumulatorPosition] =
            word_for(accumulator);
        for(size_t position = 0; position < fixture.state_order->size();
            ++position)
        {
            input_locations.push_back(TransitionLocation::register_file(
                static_cast<int16_t>(position)));
            if(position >= BytecodeStateOrder::FirstFramePosition)
            {
                register_file[position] =
                    word_for(Value::from_smi(static_cast<int64_t>(position)));
            }
        }

        std::vector<TransitionInstruction> program =
            emit_side_exit_transition_program(
                *fixture.session.storage(), *fixture.state_order,
                {fixture.region->id(), std::move(input_locations)});

        ASSERT_FALSE(program.empty());
        ASSERT_EQ(3u, fixture.code_object->n_locals +
                          fixture.code_object->n_temporaries);
        ASSERT_EQ(8u, fixture.code_object->get_interpreter_below_fp_slots());
        execution.frame_pointer[-8] = Value::from_smi(99);
        execution.frame_pointer[0] = Value::from_smi(17);
        execution.frame_pointer[1] = Value::from_smi(23);
        EXPECT_EQ(2u, program.front().scratch_slot_count());
        TransitionExecutionContext &context =
            fixture.context.thread()->transition_execution_context();
        std::ranges::copy(register_file, context.register_file().begin());
        Value result = cl_execute_transition_program(
            fixture.context.thread(), program.data(), execution.frame_pointer);

        EXPECT_EQ(accumulator, result);
        EXPECT_EQ(fixture.code_object,
                  execution.frame_pointer[FrameHeaderCodeObjectOffset]
                      .get_ptr<CodeObject>());
        EXPECT_EQ(fixture.code_object->code.data(),
                  decode_frame_payload_ptr<const uint8_t *>(
                      execution.frame_pointer[FrameHeaderSavedPcOffset]));
        EXPECT_EQ(Value::not_present(), execution.frame_pointer[-8]);
        EXPECT_EQ(Value::from_smi(17), execution.frame_pointer[0]);
        EXPECT_EQ(Value::from_smi(23), execution.frame_pointer[1]);
        for(size_t position = BytecodeStateOrder::FirstFramePosition;
            position < fixture.state_order->size(); ++position)
        {
            const int32_t offset =
                fixture.state_order->frame_offset_at(position);
            if(offset < 0)
                EXPECT_EQ(Value::from_smi(static_cast<int64_t>(position)),
                          execution.frame_pointer[offset]);
        }
    }

    TEST(TransitionProgramEmitter, ReadsSpillBeforeClearingDeadTemporary)
    {
        EmitterFixture fixture;
        auto input = fixture.builder.make_instruction<ParameterInstruction>();
        auto empty = fixture.builder.make_instruction<NotPresentInstruction>();
        std::vector<ProgramValueRef> captured(fixture.state_order->size(),
                                              ProgramValueRef(input));
        captured.back() = ProgramValueRef(empty);
        captured[captured.size() - 2] = ProgramValueRef(empty);
        captured.resize(fixture.state_order->snapshot_size(),
                        ProgramValueRef(empty));
        auto exit =
            fixture.builder.make_instruction<ExitToInterpreterInstruction>(
                captured, BytecodePCOffset{0});
        std::array parameters = {input.id()};
        std::array instructions = {empty.id(), exit.id()};
        auto *region =
            fixture.builder.make_side_exit_region(parameters, instructions);
        int16_t spill =
            static_cast<int16_t>(fixture.state_order->lowest_frame_offset());
        SideExitBinding binding{region->id(),
                                {TransitionLocation::stack(spill)}};
        auto program = emit_side_exit_transition_program(
            *fixture.session.storage(), *fixture.state_order, binding);
        ASSERT_GE(program.size(), 4u);
        EXPECT_EQ(TransitionInstructionKind::NotPresent, program[1].kind());
        EXPECT_EQ(2u, program.front().scratch_slot_count());
        ExecutionStorage execution;
        execution.frame_pointer[spill] = Value::from_smi(42);
        execution.frame_pointer[spill + 1] = Value::from_smi(43);
        Value result = cl_execute_transition_program(
            fixture.context.thread(), program.data(), execution.frame_pointer);
        EXPECT_EQ(word_for(result), word_for(Value::from_smi(42)));
        EXPECT_TRUE(execution.frame_pointer[spill].is_not_present());
        EXPECT_TRUE(execution.frame_pointer[spill + 1].is_not_present());
    }

    TEST(TransitionProgramEmitter, EmitsAndExecutesBoxF64)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 0;
        code_object->n_locals = 0;
        code_object->n_temporaries = 0;
        BytecodeStateOrder state_order(*code_object);
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);

        ParameterF64Instruction region_f64 =
            builder.make_instruction<ParameterF64Instruction>();
        BoxF64Instruction region_box =
            builder.make_instruction<BoxF64Instruction>(F64Ref(region_f64));
        std::vector<ProgramValueRef> captured(state_order.size(),
                                              ProgramValueRef(region_box));
        auto empty = builder.make_instruction<NotPresentInstruction>();
        captured.resize(state_order.snapshot_size(), ProgramValueRef(empty));
        ExitToInterpreterInstruction exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                captured, BytecodePCOffset{0});
        std::array parameter_ids = {region_f64.id()};
        std::array instruction_ids = {region_box.id(), empty.id(), exit.id()};
        SideExitRegion *region =
            builder.make_side_exit_region(parameter_ids, instruction_ids);

        SideExitBinding binding{region->id(),
                                {TransitionLocation::register_file(32)}};
        auto program = emit_side_exit_transition_program(*session.storage(),
                                                         state_order, binding);

        ASSERT_GE(program.size(), 3u);
        EXPECT_EQ(TransitionInstructionKind::BoxF64, program[1].kind());
        EXPECT_EQ(TransitionLocation::register_file(32),
                  program[1].box_f64_source());

        constexpr uint64_t Bits = 0x8000000000000000;
        ExecutionStorage execution;
        TransitionExecutionContext &execution_context =
            context.thread()->transition_execution_context();
        execution_context.register_file()[32] = Bits;
        Value result = cl_execute_transition_program(
            context.thread(), program.data(), execution.frame_pointer);

        ASSERT_TRUE(result.is_ptr());
        double value = native_cast<Float>(result)->value();
        EXPECT_EQ(Bits, std::bit_cast<uint64_t>(value));
    }

    TEST(TransitionProgramEmitter, OmitsCanonicalFrameLocationTransfers)
    {
        EmitterFixture fixture;
        std::vector<TransitionLocation> input_locations = {
            TransitionLocation::register_file(0)};
        for(size_t position = BytecodeStateOrder::FirstFramePosition;
            position < fixture.state_order->size(); ++position)
        {
            input_locations.push_back(
                TransitionLocation::stack(static_cast<int16_t>(
                    fixture.state_order->frame_offset_at(position))));
        }

        std::vector<TransitionInstruction> program =
            emit_side_exit_transition_program(
                *fixture.session.storage(), *fixture.state_order,
                {fixture.region->id(), std::move(input_locations)});

        ASSERT_EQ(6u, program.size());
        EXPECT_EQ(TransitionInstructionKind::BeginTransition,
                  program.front().kind());
        EXPECT_EQ(TransitionInstructionKind::ResumeInterpreter,
                  program.back().kind());
        for(const auto &instruction: program)
        {
            if(instruction.kind() != TransitionInstructionKind::Transfer)
                continue;
            auto destination = instruction.transfer_destination();
            EXPECT_TRUE(destination == TransitionLocation::scratch(0) ||
                        destination == TransitionLocation::stack(
                                           FrameHeaderContinuationOffset) ||
                        destination == TransitionLocation::stack(
                                           FrameHeaderSavedOperandOffset));
        }
    }

    TEST(TransitionProgramEmitter, UsesMoveScratchForAFrameCycle)
    {
        EmitterFixture fixture;
        ExecutionStorage execution;
        std::array<uint64_t, 1> register_file = {word_for(Value::from_smi(71))};
        std::vector<TransitionLocation> input_locations = {
            TransitionLocation::register_file(0),
        };

        for(size_t position = BytecodeStateOrder::FirstFramePosition;
            position < fixture.state_order->size(); ++position)
        {
            int32_t destination =
                fixture.state_order->frame_offset_at(position);
            int32_t source = destination;
            if(destination == local_register(0))
            {
                source = fixture.state_order->frame_offset_at(position + 1);
            }
            else if(destination == local_register(1))
            {
                source = fixture.state_order->frame_offset_at(position - 1);
            }
            input_locations.push_back(
                TransitionLocation::stack(static_cast<int16_t>(source)));
            execution.frame_pointer[source] =
                Value::from_smi(static_cast<int64_t>(position));
        }

        std::vector<TransitionInstruction> program =
            emit_side_exit_transition_program(
                *fixture.session.storage(), *fixture.state_order,
                {fixture.region->id(), std::move(input_locations)});

        EXPECT_EQ(3u, program.front().scratch_slot_count());
        TransitionExecutionContext &context =
            fixture.context.thread()->transition_execution_context();
        std::ranges::copy(register_file, context.register_file().begin());
        Value result = cl_execute_transition_program(
            fixture.context.thread(), program.data(), execution.frame_pointer);

        EXPECT_EQ(Value::from_smi(71), result);
        EXPECT_EQ(fixture.code_object,
                  execution.frame_pointer[FrameHeaderCodeObjectOffset]
                      .get_ptr<CodeObject>());
        for(size_t position = BytecodeStateOrder::FirstFramePosition;
            position < fixture.state_order->size(); ++position)
        {
            const int32_t offset =
                fixture.state_order->frame_offset_at(position);
            if(offset < 0)
                EXPECT_EQ(Value::from_smi(static_cast<int64_t>(position)),
                          execution.frame_pointer[offset]);
        }
    }

    TEST(TransitionProgramEmitter,
         RestoresOperatorContinuationAcrossOverlappingSpills)
    {
        EmitterFixture fixture;
        ExecutionStorage execution;
        BytecodeStateTracker<ProgramValueRef> tracker(*fixture.code_object);
        auto &builder = fixture.builder;
        auto operand = builder.make_instruction<ParameterInstruction>();
        auto result = builder.make_instruction<ParameterInstruction>();
        auto index = builder.make_instruction<ParameterInstruction>();
        auto empty = builder.make_instruction<NotPresentInstruction>();
        std::vector<ProgramValueRef> ordinary(tracker.order().size(),
                                              ProgramValueRef(empty));
        ordinary[BytecodeStateOrder::AccumulatorPosition] =
            ProgramValueRef(operand);
        auto state = tracker.make_state_from_block_parameters(ordinary);
        auto captured = tracker.continuation_snapshot_values(
            state, ProgramValueRef(result), ProgramValueRef(index),
            ProgramValueRef(operand));
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            captured, BytecodePCOffset{0});
        const SideExitRegion *region = builder.make_side_exit_region(
            std::array{operand.id(), result.id(), index.id()},
            std::array{empty.id(), exit.id()});

        // Each spill occupies the other value's destination. Either serial
        // store order would destroy an input.
        SideExitBinding binding{
            region->id(),
            {TransitionLocation::stack(FrameHeaderContinuationOffset),
             TransitionLocation::register_file(0),
             TransitionLocation::stack(FrameHeaderSavedOperandOffset)}};
        const auto program = emit_side_exit_transition_program(
            *fixture.session.storage(), tracker.order(), binding);
        Value *fp = execution.frame_pointer;
        Value saved = Value::from_oop(fixture.code_object);
        fp[FrameHeaderContinuationOffset] = saved;
        fp[FrameHeaderSavedOperandOffset] = Value::from_smi(7);
        ThreadState *thread = fixture.context.thread();
        thread->transition_execution_context().register_file()[0] =
            word_for(Value::NotImplemented());

        EXPECT_EQ(Value::NotImplemented(),
                  cl_execute_transition_program(thread, program.data(), fp));
        EXPECT_EQ(Value::from_smi(7), fp[FrameHeaderContinuationOffset]);
        EXPECT_EQ(saved, fp[FrameHeaderSavedOperandOffset]);
    }

    TEST(TransitionProgramEmitter, RecoversOverlappingSpillsInPlace)
    {
        EmitterFixture fixture;
        const BytecodeStateOrder &order = *fixture.state_order;
        ASSERT_EQ(2u, order.n_locals());
        ASSERT_EQ(1u, order.n_temporaries());
        ExecutionStorage execution;
        Value *fp = execution.frame_pointer;
        std::fill(fixture.code_object->interpreter_frame_low(fp), fp,
                  Value::from_smi(99));
        fp[-1] = Value::from_smi(11);
        fp[-2] = Value::from_smi(22);

        // The first spill feeds both the accumulator and the second local.
        // Both spills overlap the bytecode state restored after the moves.
        std::vector<TransitionLocation> sources{TransitionLocation::stack(-1)};
        for(int16_t offset = FrameHeaderCompiledReturnPcOffset; offset >= 0;
            --offset)
        {
            fp[offset] = Value::from_smi(100 + offset);
            sources.push_back(TransitionLocation::stack(offset));
        }
        sources.push_back(TransitionLocation::stack(-2));
        sources.push_back(TransitionLocation::stack(-1));
        sources.push_back(TransitionLocation::register_file(0));
        auto &context =
            fixture.context.thread()->transition_execution_context();
        context.register_file()[0] = word_for(Value::from_smi(33));

        const auto program = emit_side_exit_transition_program(
            *fixture.session.storage(), order,
            {fixture.region->id(), std::move(sources)});
        Value result = cl_execute_transition_program(fixture.context.thread(),
                                                     program.data(), fp);

        EXPECT_EQ(Value::from_smi(11), result);
        for(int32_t offset = 0; offset < FrameAboveFpSlots; ++offset)
            EXPECT_EQ(Value::from_smi(100 + offset), fp[offset]);
        EXPECT_EQ(Value::from_smi(22), fp[-5]);
        EXPECT_EQ(Value::from_smi(11), fp[-6]);
        EXPECT_EQ(Value::from_smi(33), fp[-7]);
        EXPECT_EQ(Value::not_present(), fp[-8]);
        EXPECT_EQ(Value::not_present(), fp[-4]);
        EXPECT_EQ(Value::not_present(), fp[-3]);
        EXPECT_EQ(Value::from_oop(fixture.code_object), fp[-2]);
        EXPECT_EQ(encode_frame_payload_ptr(fixture.code_object->code.data()),
                  fp[-1]);
    }

    TEST(TransitionProgramEmitter, PreservesRepeatedLocationsInParameterOrder)
    {
        EmitterFixture fixture;
        SideExitBinding binding{fixture.region->id(), {}};
        for(size_t i = 0; i < fixture.state_order->size(); ++i)
        {
            binding.arguments.push_back(
                TransitionLocation::register_file(i % 2));
        }
        auto program = emit_side_exit_transition_program(
            *fixture.session.storage(), *fixture.state_order, binding);

        ExecutionStorage execution;
        auto &context =
            fixture.context.thread()->transition_execution_context();
        context.register_file()[0] = word_for(Value::from_smi(41));
        context.register_file()[1] = word_for(Value::from_smi(73));
        Value result = cl_execute_transition_program(
            fixture.context.thread(), program.data(), execution.frame_pointer);
        EXPECT_EQ(Value::from_smi(41), result);
        for(size_t i = BytecodeStateOrder::FirstFramePosition;
            i < fixture.state_order->size(); ++i)
        {
            const int32_t offset = fixture.state_order->frame_offset_at(i);
            if(offset < 0)
                EXPECT_EQ(Value::from_smi(i % 2 == 0 ? 41 : 73),
                          execution.frame_pointer[offset]);
        }
    }

    TEST(TransitionProgramEmitter, RejectsMismatchedBindingArity)
    {
        EmitterFixture fixture;
        for(size_t count:
            {fixture.state_order->size() - 1, fixture.state_order->size() + 1})
        {
            SideExitBinding binding{
                fixture.region->id(),
                std::vector<TransitionLocation>(
                    count, TransitionLocation::register_file(0))};
            EXPECT_DEATH(
                (void)emit_side_exit_transition_program(
                    *fixture.session.storage(), *fixture.state_order, binding),
                "binding arguments do not match side-exit region parameters");
        }
    }

    TEST(TransitionProgramEmitter, RejectsAnUnsupportedRetainedInstruction)
    {
        EXPECT_DEATH(
            ([] {
                EmitterFixture fixture;
                ConstInstruction constant =
                    fixture.builder.make_instruction<ConstInstruction>(
                        Value::None());
                std::array instructions = {
                    constant.id(), fixture.region->instruction_ids().back()};
                auto parameters = fixture.region->parameter_ids();
                auto *region = fixture.builder.make_side_exit_region(
                    parameters, instructions);
                SideExitBinding binding{
                    region->id(), std::vector<TransitionLocation>(
                                      parameters.size(),
                                      TransitionLocation::register_file(0))};
                (void)emit_side_exit_transition_program(
                    *fixture.session.storage(), *fixture.state_order, binding);
            }()),
            "unsupported instruction in transition program");
    }

}  // namespace cl::jit
