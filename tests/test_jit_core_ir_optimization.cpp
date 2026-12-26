#include "jit/core_ir_optimization.h"
#include "memory/root.h"

#include "builtin_types/float.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <utility>

namespace cl::jit
{
    TEST(JitCoreIROptimization, RunsConstantFoldingInTheCorePipeline)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        constexpr uint64_t input_bits = 0x4004000000000000;
        StackRoot<TValue<Float>> floating(
            context.thread(), context.thread()->make_object_value<Float>(
                                  std::bit_cast<double>(input_bits)));
        CompilationSession session{*context.thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        Value retained = builder.retain_and_pin_value(floating.raw_value());
        ConstInstruction constant =
            builder.emplace_instruction<ConstInstruction>(entry, retained);
        UnboxF64Instruction unbox =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(constant));
        NegF64Instruction neg = builder.emplace_instruction<NegF64Instruction>(
            entry, F64Ref(unbox));
        BoxF64Instruction boxed =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(neg));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(boxed));
        ControlFlowGraph *graph = builder.finalize();

        auto optimization = optimize_core_ir(session, *graph);

        ASSERT_TRUE(optimization);
        EXPECT_TRUE(std::move(optimization).value());
        ASSERT_EQ(3u, entry->instructions().size());
        ConstF64Instruction folded =
            entry->instruction_at(0).as<ConstF64Instruction>();
        EXPECT_EQ(std::bit_cast<uint64_t>(-std::bit_cast<double>(input_bits)),
                  folded.bits());
        EXPECT_EQ(folded.id(), entry->instruction_at(1)
                                   .as<BoxF64Instruction>()
                                   .source()
                                   .instruction_id());
    }

}  // namespace cl::jit
