#include "builtin_types/float.h"
#include "bytecode/bytecode_operands.h"
#include "jit/transition_executor.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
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

        uint64_t stack_word(Value *location)
        {
            uint64_t result;
            std::memcpy(&result, location, sizeof(result));
            return result;
        }
    }  // namespace

    TEST(TransitionExecutor, ReturnsAccumulatorAndRestoresFrameAtResumeOffset)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"x = 1\n");
        code_object->n_locals = 1;
        code_object->interpreter_below_fp_slots = FrameBelowFpSlots + 2;
        Value expected = Value::from_smi(123);
        std::array<Value, 16> stack = {};
        Value *frame_pointer = stack.data() + 8;
        TransitionProgramBuilder builder;
        builder.emplace_transfer(TransitionLocation::scratch(0),
                                 TransitionLocation::register_file(1));
        builder.emplace_transfer(TransitionLocation::stack(local_register(0)),
                                 TransitionLocation::scratch(0));
        const auto resume_offset =
            read_bytecode_header(code_object->code.data()).layout().length();
        ASSERT_LT(resume_offset, code_object->code.size());
        builder.emplace_resume_interpreter(code_object, resume_offset);
        std::vector<TransitionInstruction> instructions =
            std::move(builder).finalize();

        TransitionExecutionContext &context =
            vm.thread()->transition_execution_context();
        context.register_file()[1] = word_for(expected);
        Value result = cl_execute_transition_program(
            vm.thread(), instructions.data(), frame_pointer);

        EXPECT_EQ(expected, result);
        EXPECT_EQ(code_object->code.data() + resume_offset,
                  decode_frame_payload_ptr<const uint8_t *>(
                      frame_pointer[FrameHeaderSavedPcOffset]));
        EXPECT_EQ(
            code_object,
            frame_pointer[FrameHeaderCodeObjectOffset].get_ptr<CodeObject>());
        EXPECT_EQ(expected, frame_pointer[local_register(0)]);
        EXPECT_EQ(Value::not_present(),
                  frame_pointer[-6]);  // Only padding is cleared.
    }

    TEST(TransitionExecutor, PreservesArbitraryTransferBits)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"");
        constexpr uint64_t Bits = 0xfedcba9876543210;
        Value accumulator = Value::from_smi(1);
        std::array<Value, 16> stack = {};
        Value *frame_pointer = stack.data() + 8;
        TransitionProgramBuilder builder;
        builder.emplace_transfer(TransitionLocation::stack(1),
                                 TransitionLocation::register_file(0));
        builder.emplace_transfer(TransitionLocation::scratch(0),
                                 TransitionLocation::register_file(1));
        builder.emplace_resume_interpreter(code_object, 0);
        std::vector<TransitionInstruction> instructions =
            std::move(builder).finalize();

        TransitionExecutionContext &context =
            vm.thread()->transition_execution_context();
        context.register_file()[0] = Bits;
        context.register_file()[1] = word_for(accumulator);
        Value result = cl_execute_transition_program(
            vm.thread(), instructions.data(), frame_pointer);

        EXPECT_EQ(accumulator, result);
        EXPECT_EQ(
            code_object,
            frame_pointer[FrameHeaderCodeObjectOffset].get_ptr<CodeObject>());
        EXPECT_EQ(Bits, stack_word(frame_pointer + 1));
    }

    TEST(TransitionExecutor, BoxesExactF64Bits)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"");
        constexpr std::array<uint64_t, 3> TestBits = {
            uint64_t{0x0000000000000000}, uint64_t{0x8000000000000000},
            uint64_t{0x7ff8000000000042}};

        for(uint64_t bits: TestBits)
        {
            std::array<Value, 16> stack = {};
            Value *frame_pointer = stack.data() + 8;
            TransitionProgramBuilder builder;
            TransitionLocation boxed =
                builder.emplace_box_f64(TransitionLocation::register_file(32));
            builder.emplace_transfer(TransitionLocation::scratch(0), boxed);
            builder.emplace_transfer(TransitionLocation::stack(-5), boxed);
            builder.emplace_resume_interpreter(code_object, 0);
            std::vector<TransitionInstruction> instructions =
                std::move(builder).finalize();

            TransitionExecutionContext &context =
                vm.thread()->transition_execution_context();
            context.register_file()[32] = bits;
            Value result = cl_execute_transition_program(
                vm.thread(), instructions.data(), frame_pointer);

            ASSERT_TRUE(result.is_ptr());
            EXPECT_EQ(result, frame_pointer[-5]);
            double value = native_cast<Float>(result)->value();
            EXPECT_EQ(bits, std::bit_cast<uint64_t>(value));
        }
    }

    TEST(TransitionExecutionContext, ReusesAndGrowsScratchStorage)
    {
        TransitionExecutionContext context;
        std::span<uint64_t> initial = context.ensure_scratch(2);
        initial[0] = 17;

        std::span<uint64_t> same_size = context.ensure_scratch(2);
        EXPECT_EQ(17u, same_size[0]);

        std::span<uint64_t> grown = context.ensure_scratch(8);
        EXPECT_EQ(8u, grown.size());
        EXPECT_EQ(17u, grown[0]);
    }

    TEST(TransitionProgramVerifier, RejectsRegisterFileDestination)
    {
        test::VmTestContext vm;
        CodeObject *code_object = vm.compile_file(L"");
        EXPECT_DEATH(
            {
                TransitionProgramBuilder builder;
                builder.emplace_transfer(TransitionLocation::register_file(0),
                                         TransitionLocation::stack(-1));
                builder.emplace_resume_interpreter(code_object, 0);
                (void)std::move(builder).finalize();
            },
            "writes its register file");
    }

}  // namespace cl::jit
