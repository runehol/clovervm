#include "jit/transition_program.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cl::jit
{
    TEST(TransitionLocation, PreservesAreaAndOffset)
    {
        TransitionLocation register_file =
            TransitionLocation::register_file(17);
        TransitionLocation stack = TransitionLocation::stack(-12);
        TransitionLocation scratch = TransitionLocation::scratch(23);

        EXPECT_EQ(TransitionLocationArea::RegisterFile, register_file.area());
        EXPECT_EQ(17, register_file.offset());
        EXPECT_EQ(TransitionLocationArea::Stack, stack.area());
        EXPECT_EQ(-12, stack.offset());
        EXPECT_EQ(TransitionLocationArea::Scratch, scratch.area());
        EXPECT_EQ(23, scratch.offset());
        EXPECT_EQ(stack, TransitionLocation::stack(-12));
        EXPECT_NE(stack, TransitionLocation::stack(-11));
        EXPECT_NE(scratch, TransitionLocation::register_file(23));

        EXPECT_EQ(0x00110000u, std::bit_cast<uint32_t>(register_file));
        EXPECT_EQ(0xfff40001u, std::bit_cast<uint32_t>(stack));
        EXPECT_EQ(0x00170002u, std::bit_cast<uint32_t>(scratch));
        EXPECT_EQ(std::bit_cast<uint32_t>(stack),
                  std::bit_cast<uint32_t>(TransitionLocation::stack(-12)));
    }

    TEST(TransitionInstruction, ConstructsTransitionSpecificInstructions)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        TransitionInstruction begin =
            TransitionInstruction::begin_transition(0);
        TransitionInstruction transfer = TransitionInstruction::transfer(
            TransitionLocation::stack(-4),
            TransitionLocation::register_file(1));
        TransitionInstruction box = TransitionInstruction::box_f64(
            TransitionLocation::register_file(32));
        TransitionInstruction resume =
            TransitionInstruction::resume_interpreter(code_object, 0);

        EXPECT_EQ(TransitionInstructionKind::BeginTransition, begin.kind());
        EXPECT_EQ(0u, begin.scratch_slot_count());
        EXPECT_EQ(TransitionInstructionKind::Transfer, transfer.kind());
        EXPECT_EQ(TransitionLocation::register_file(1),
                  transfer.transfer_source());
        EXPECT_EQ(TransitionLocation::stack(-4),
                  transfer.transfer_destination());
        EXPECT_EQ(TransitionInstructionKind::BoxF64, box.kind());
        EXPECT_EQ(TransitionLocation::register_file(32), box.box_f64_source());
        EXPECT_EQ(TransitionInstructionKind::ResumeInterpreter, resume.kind());
        EXPECT_EQ(code_object, resume.interpreter_code_object());
        EXPECT_EQ(0u, resume.resume_pc_offset());
    }

    TEST(TransitionInstruction, PatchesInitialScratchRequirement)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        std::vector<TransitionInstruction> instructions;
        instructions.push_back(TransitionInstruction::begin_transition(0));
        instructions.push_back(TransitionInstruction::transfer(
            TransitionLocation::scratch(3),
            TransitionLocation::register_file(0)));
        instructions.push_back(
            TransitionInstruction::resume_interpreter(code_object, 0));

        instructions.front().set_frame_adjustments(6, 32);
        instructions.front().set_scratch_slot_count(4);

        EXPECT_EQ(6u, instructions.front().fp_delta_slots());
        EXPECT_EQ(32u, instructions.front().recovery_frame_slots());

        EXPECT_EQ(4u, instructions.front().scratch_slot_count());
        EXPECT_EQ(TransitionInstructionKind::Transfer, instructions[1].kind());
    }

    TEST(TransitionInstruction, UsesInstructionCompatibleKinds)
    {
        static_assert(
            std::is_same_v<std::underlying_type_t<TransitionInstructionKind>,
                           std::underlying_type_t<InstructionKind>>);
        EXPECT_LE(static_cast<uint16_t>(InstructionFamilyKind::Count),
                  static_cast<uint16_t>(ReservedInstructionFamily));
        EXPECT_EQ(
            ReservedInstructionFamily,
            static_cast<uint16_t>(TransitionInstructionKind::BeginTransition) &
                InstructionFamilyMask);
    }

    TEST(TransitionProgramBuilder, KeepsScratchCountCurrentWhileAppending)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        TransitionProgramBuilder builder;
        builder.emplace_transfer(TransitionLocation::scratch(3),
                                 TransitionLocation::stack(-2));
        builder.emplace_transfer(TransitionLocation::stack(-1),
                                 TransitionLocation::scratch(3));
        builder.emplace_transfer(TransitionLocation::scratch(0),
                                 TransitionLocation::stack(-1));
        builder.emplace_resume_interpreter(code_object, 0);

        std::vector<TransitionInstruction> instructions =
            std::move(builder).finalize();

        ASSERT_EQ(5u, instructions.size());
        EXPECT_EQ(4u, instructions.front().scratch_slot_count());
    }

    TEST(TransitionProgramBuilder, BoxF64ProducesImplicitScratchResult)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        TransitionProgramBuilder builder;
        TransitionLocation boxed =
            builder.emplace_box_f64(TransitionLocation::register_file(32));
        builder.emplace_transfer(TransitionLocation::scratch(0), boxed);
        builder.emplace_resume_interpreter(code_object, 0);

        std::vector<TransitionInstruction> instructions =
            std::move(builder).finalize();

        ASSERT_EQ(4u, instructions.size());
        EXPECT_EQ(TransitionLocation::scratch(1), boxed);
        EXPECT_EQ(2u, instructions.front().scratch_slot_count());
        EXPECT_EQ(TransitionInstructionKind::BoxF64, instructions[1].kind());
        EXPECT_EQ(TransitionLocation::register_file(32),
                  instructions[1].box_f64_source());
    }

    TEST(TransitionProgramBuilder, BoxF64RejectsUninitializedScratchSource)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        EXPECT_DEATH(
            {
                TransitionProgramBuilder builder;
                TransitionLocation boxed =
                    builder.emplace_box_f64(TransitionLocation::scratch(3));
                builder.emplace_transfer(TransitionLocation::scratch(0), boxed);
                builder.emplace_resume_interpreter(code_object, 0);
                (void)std::move(builder).finalize();
            },
            "reads uninitialized scratch");
    }

    TEST(TransitionProgramBuilder, ResumeRequiresAccumulatorScratch)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        TransitionProgramBuilder builder;
        builder.append_instruction(TransitionInstruction::transfer(
            TransitionLocation::stack(-1),
            TransitionLocation::register_file(0)));
        builder.emplace_transfer(TransitionLocation::scratch(0),
                                 TransitionLocation::stack(-1));
        builder.emplace_resume_interpreter(code_object, 0);

        std::vector<TransitionInstruction> instructions =
            std::move(builder).finalize();

        EXPECT_EQ(1u, instructions.front().scratch_slot_count());
    }

    TEST(TransitionProgramBuilder, RejectsUninitializedScratchRead)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        EXPECT_DEATH(
            {
                TransitionProgramBuilder builder;
                builder.emplace_transfer(TransitionLocation::stack(-1),
                                         TransitionLocation::scratch(0));
                builder.emplace_resume_interpreter(code_object, 0);
                (void)std::move(builder).finalize();
            },
            "reads uninitialized scratch");
    }

    TEST(TransitionProgramBuilder, RequiresFinalTerminal)
    {
        EXPECT_DEATH(
            {
                TransitionProgramBuilder builder;
                builder.emplace_transfer(TransitionLocation::stack(-1),
                                         TransitionLocation::register_file(0));
                (void)std::move(builder).finalize();
            },
            "no final terminal instruction");
    }

    TEST(TransitionProgram, FormatsBodyPositions)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        TransitionProgramBuilder builder;
        builder.emplace_transfer(TransitionLocation::scratch(0),
                                 TransitionLocation::register_file(1));
        builder.emplace_transfer(TransitionLocation::stack(-3),
                                 TransitionLocation::scratch(0));
        builder.emplace_resume_interpreter(code_object, 0);
        std::vector<TransitionInstruction> instructions =
            std::move(builder).finalize();

        EXPECT_EQ(
            "transition {\n"
            "  0: begin_transition {scratch_slots = 1, fp_delta_slots = 0, "
            "recovery_frame_slots = 0}\n"
            "  1: transfer scratch[0], register_file[1]\n"
            "  2: transfer stack[-3], scratch[0]\n"
            "  3: resume_interpreter "
            "{code_object = <embedded>, resume_pc_offset = 0}\n"
            "}\n",
            format_transition_program(instructions));
    }

    TEST(TransitionProgram, FormatsBoxF64)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"");
        TransitionProgramBuilder builder;
        TransitionLocation boxed =
            builder.emplace_box_f64(TransitionLocation::register_file(32));
        builder.emplace_transfer(TransitionLocation::scratch(0), boxed);
        builder.emplace_resume_interpreter(code_object, 0);
        std::vector<TransitionInstruction> instructions =
            std::move(builder).finalize();

        EXPECT_EQ(
            "transition {\n"
            "  0: begin_transition {scratch_slots = 2, fp_delta_slots = 0, "
            "recovery_frame_slots = 0}\n"
            "  1: box_f64 register_file[32]\n"
            "  2: transfer scratch[0], scratch[1]\n"
            "  3: resume_interpreter "
            "{code_object = <embedded>, resume_pc_offset = 0}\n"
            "}\n",
            format_transition_program(instructions));
    }

}  // namespace cl::jit
