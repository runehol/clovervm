#include "jit/bytecode_temporary_liveness.h"

#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace cl::jit
{
    namespace
    {
        class JitBytecodeTemporaryLiveness : public ::testing::Test
        {
        protected:
            test::VmTestContext context;
            ThreadState::ActivationScope activation{context.thread()};
            Scope *scope = context.vm().make_immortal_internal_raw<Scope>(
                context.thread(), nullptr);
            CodeObjectBuilder code{
                &context.vm(), nullptr, context.vm().global_builtins_module(),
                scope,
                context.vm().get_or_create_interned_string_value(
                    L"<temporary-liveness>")};

            void SetUp() override
            {
                code.configure_positional_function(0);
                scope->register_slot_index_for_write(
                    context.thread(),
                    interned_string(context.thread(), L"local"));
            }
        };
    }  // namespace

    TEST_F(JitBytecodeTemporaryLiveness, LocalsOnly)
    {
        code.emit_mov_smi(0, local_register(0), 1).value();
        code.emit_ldar(0, local_register(0)).value();
        code.emit_return(0).value();
        CodeObject *object = code.finalize().value();
        ASSERT_EQ(0u, object->n_temporaries);
        BytecodeDecoder decoder(*object);
        BytecodeTemporaryLiveness live(*object, decoder);
        live.prepare_block(decoder.blocks()[0]);
    }

    TEST_F(JitBytecodeTemporaryLiveness, OverwriteAndReadBeforeWriteAcrossWords)
    {
        {
            CodeObjectBuilder::TemporaryReg t(code, 65);
            code.emit_mov_smi(0, t[64], 1).value();
            code.emit_mov_smi(0, t[64], 2).value();
            code.emit_mov(0, t[0], t[64]).value();
            code.emit_mov(0, t[0], t[0]).value();
            code.emit_ldar(0, t[0]).value();
            code.emit_return(0).value();
        }
        CodeObject *object = code.finalize().value();
        ASSERT_EQ(1u, object->n_locals);
        BytecodeDecoder decoder(*object);
        BytecodeTemporaryLiveness live(*object, decoder);
        live.prepare_block(decoder.blocks()[0]);
        // Enter occupies index zero.
        EXPECT_FALSE(live.live_before(2, 64));
        EXPECT_TRUE(live.live_before(3, 64));
        EXPECT_FALSE(live.live_before(3, 0));
        EXPECT_TRUE(live.live_before(4, 0));
        EXPECT_FALSE(live.live_before(4, 64));
        EXPECT_TRUE(live.live_before(5, 0));
        EXPECT_FALSE(live.live_before(6, 0));
    }

    TEST_F(JitBytecodeTemporaryLiveness, ImplicitReceiverBeyondSignedByte)
    {
        // One local and 126 temporaries put the pair at fp[-128..-129].
        {
            CodeObjectBuilder::TemporaryReg t(code, 128);
            code.emit_call_method_positional(0, t[126], 0).value();
            code.emit_return(0).value();
        }
        CodeObject *object = code.finalize().value();
        BytecodeDecoder decoder(*object);
        BytecodeTemporaryLiveness live(*object, decoder);
        live.prepare_block(decoder.blocks()[0]);
        EXPECT_FALSE(live.live_before(1, 125));
        EXPECT_TRUE(live.live_before(1, 126));
        EXPECT_TRUE(live.live_before(1, 127));
    }

    TEST_F(JitBytecodeTemporaryLiveness, BranchCombinesBothSuccessors)
    {
        JumpTarget alternate(&code);
        JumpTarget join(&code);
        {
            CodeObjectBuilder::TemporaryReg t(code, 2);
            code.emit_mov_smi(0, t[0], 1).value();
            code.emit_mov_smi(0, t[1], 2).value();
            code.emit_lda_true(0).value();
            code.emit_jump_if_false(0, alternate).value();
            code.emit_mov(0, t[0], t[1]).value();
            code.emit_jump(0, join).value();
            alternate.resolve().value();
            code.emit_lda_none(0).value();
            join.resolve().value();
            code.emit_ldar(0, t[0]).value();
            code.emit_return(0).value();
        }
        CodeObject *object = code.finalize().value();
        BytecodeDecoder decoder(*object);
        BytecodeTemporaryLiveness live(*object, decoder);
        ASSERT_EQ(4u, decoder.blocks().size());
        live.prepare_block(decoder.blocks()[2]);
        EXPECT_TRUE(live.live_before(0, 0));
        EXPECT_FALSE(live.live_before(0, 1));
        live.prepare_block(decoder.blocks()[1]);
        EXPECT_FALSE(live.live_before(0, 0));
        EXPECT_TRUE(live.live_before(0, 1));
        live.prepare_block(decoder.blocks()[0]);
        EXPECT_TRUE(live.live_before(4, 0));
        EXPECT_TRUE(live.live_before(4, 1));
    }

    TEST_F(JitBytecodeTemporaryLiveness, LoopBackedgeKeepsHeaderInputLive)
    {
        JumpTarget header(&code);
        JumpTarget exit(&code);
        {
            CodeObjectBuilder::TemporaryReg t(code, 1);
            code.emit_mov_smi(0, t[0], 1).value();
            header.resolve().value();
            code.emit_ldar(0, t[0]).value();
            code.emit_jump_if_false(0, exit).value();
            code.emit_loop_jump(0, header).value();
            exit.resolve().value();
            code.emit_return(0).value();
        }
        CodeObject *object = code.finalize().value();
        BytecodeDecoder decoder(*object);
        BytecodeTemporaryLiveness live(*object, decoder);
        ASSERT_EQ(4u, decoder.blocks().size());
        live.prepare_block(decoder.blocks()[1]);
        EXPECT_TRUE(live.live_before(1, 0));
        live.prepare_block(decoder.blocks()[2]);
        EXPECT_TRUE(live.live_before(0, 0));
        live.prepare_block(decoder.blocks()[3]);
        EXPECT_FALSE(live.live_before(0, 0));
    }

    TEST_F(JitBytecodeTemporaryLiveness, NestedHandlersSeePreInstructionValues)
    {
        JumpTarget body(&code);
        JumpTarget outer_handler(&code);
        JumpTarget inner_handler(&code);
        {
            CodeObjectBuilder::TemporaryReg t(code, 3);
            code.emit_mov_smi(0, t[0], 1).value();
            code.emit_mov_smi(0, t[1], 2).value();
            code.emit_mov_smi(0, t[2], 3).value();
            code.emit_jump(0, body).value();
            body.resolve().value();
            code.emit_mov_smi(0, t[2], 4).value();
            ExceptionTableRangeBuilder outer(&code, outer_handler);
            code.emit_mov_smi(0, t[0], 5).value();
            ExceptionTableRangeBuilder inner(&code, inner_handler);
            code.emit_mov_smi(0, t[1], 6).value();
            inner.close();
            code.emit_lda_true(0).value();
            outer.close();
            code.emit_return(0).value();
            outer_handler.resolve().value();
            code.emit_ldar(0, t[0]).value();
            code.emit_ldar(0, t[2]).value();
            code.emit_return(0).value();
            inner_handler.resolve().value();
            code.emit_ldar(0, t[1]).value();
            code.emit_return(0).value();
        }
        CodeObject *object = code.finalize().value();
        BytecodeDecoder decoder(*object);
        BytecodeTemporaryLiveness live(*object, decoder);
        ASSERT_EQ(4u, decoder.blocks().size());
        // Only t2 is overwritten before its first protected instruction.
        live.prepare_block(decoder.blocks()[0]);
        EXPECT_TRUE(live.live_before(4, 0));
        EXPECT_TRUE(live.live_before(4, 1));
        EXPECT_FALSE(live.live_before(4, 2));

        live.prepare_block(decoder.blocks()[1]);
        EXPECT_TRUE(live.live_before(1, 0));
        EXPECT_TRUE(live.live_before(1, 2));
        EXPECT_TRUE(live.live_before(2, 1));
        EXPECT_TRUE(live.live_before(3, 0));
        EXPECT_FALSE(live.live_before(3, 1));
        EXPECT_TRUE(live.live_before(3, 2));
        EXPECT_FALSE(live.live_before(4, 0));
        EXPECT_FALSE(live.live_before(4, 2));
    }
}  // namespace cl::jit
