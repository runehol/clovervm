#include "jit/f64_box_simplification.h"

#include "builtin_types/float.h"
#include "jit/compilation_session.h"
#include "jit/core_ir_optimization.h"
#include "jit/graph_builder.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <utility>

namespace cl::jit
{
    TEST(JitF64BoxSimplification, FoldsLocalBoxUnboxPair)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterF64Instruction source =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterF64Instruction rhs =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(source));
        UnboxF64Instruction unbox =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(box));
        BinaryArithmeticF64Instruction add =
            builder.emplace_instruction<BinaryArithmeticF64Instruction>(
                entry, BinaryArithmeticF64Subkind::AddF64, F64Ref(unbox),
                F64Ref(rhs));
        BoxF64Instruction result =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(add));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        auto simplification = simplify_f64_boxing(session, *graph);

        ASSERT_TRUE(simplification);
        EXPECT_TRUE(std::move(simplification).value());
        EXPECT_FALSE(box.is_poisoned());
        EXPECT_TRUE(unbox.is_poisoned());
        BinaryArithmeticF64Instruction rewritten_add =
            entry->instruction_at(1).as<BinaryArithmeticF64Instruction>();
        EXPECT_EQ(source.id(), rewritten_add.lhs().instruction_id());
        EXPECT_EQ(rhs.id(), rewritten_add.rhs().instruction_id());
    }

    TEST(JitF64BoxSimplification,
         CorePipelineRemovesGuardAndDeadLocalBoxUnboxPair)
    {
        test::VmTestContext context;
        CompilationSession session{*context.thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterF64Instruction source =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterF64Instruction rhs =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(source));
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, std::span<const ProgramValueRef>{}, BytecodePCOffset{7});
        PointerAndShapeGuardInstruction guard =
            builder.emplace_instruction<PointerAndShapeGuardInstruction>(
                entry, TaggedValueRef(box), SnapshotRef(snapshot),
                context.vm().float_class()->get_instance_root_shape());
        UnboxF64Instruction unbox =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(guard));
        BinaryArithmeticF64Instruction add =
            builder.emplace_instruction<BinaryArithmeticF64Instruction>(
                entry, BinaryArithmeticF64Subkind::AddF64, F64Ref(unbox),
                F64Ref(rhs));
        BoxF64Instruction result =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(add));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        auto optimization = optimize_core_ir(session, *graph);

        ASSERT_TRUE(optimization);
        EXPECT_TRUE(std::move(optimization).value());
        EXPECT_TRUE(box.is_poisoned());
        EXPECT_TRUE(snapshot.is_poisoned());
        EXPECT_TRUE(guard.is_poisoned());
        EXPECT_TRUE(unbox.is_poisoned());
        ASSERT_EQ(3u, entry->instructions().size());
        BinaryArithmeticF64Instruction rewritten_add =
            entry->instruction_at(0).as<BinaryArithmeticF64Instruction>();
        EXPECT_EQ(source.id(), rewritten_add.lhs().instruction_id());
        EXPECT_EQ(rhs.id(), rewritten_add.rhs().instruction_id());
        BoxF64Instruction rewritten_result =
            entry->instruction_at(1).as<BoxF64Instruction>();
        EXPECT_EQ(rewritten_add.id(),
                  rewritten_result.source().instruction_id());
        EXPECT_EQ(rewritten_result.id(), entry->instruction_at(2)
                                             .as<BareReturnInstruction>()
                                             .return_value()
                                             .instruction_id());
    }

    TEST(JitF64BoxSimplification, KeepsUnknownIncomingValueTagged)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *first = builder.emplace_block();
        Block *second = builder.emplace_block();
        Block *destination = builder.emplace_block();
        ParameterF64Instruction floating =
            builder.emplace_parameter<ParameterF64Instruction>(first);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            first, F64Ref(floating));
        std::array<ProgramValueRef, 1> first_arguments = {ProgramValueRef(box)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            first,
            builder.make_block_edge(first, destination, first_arguments));
        ParameterInstruction preexisting =
            builder.emplace_parameter<ParameterInstruction>(second);
        std::array<ProgramValueRef, 1> second_arguments = {
            ProgramValueRef(preexisting)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            second,
            builder.make_block_edge(second, destination, second_arguments));
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(destination);
        builder.emplace_instruction<BareReturnInstruction>(
            destination, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        auto simplification = simplify_f64_boxing(session, *graph);

        ASSERT_TRUE(simplification);
        EXPECT_FALSE(std::move(simplification).value());
        EXPECT_FALSE(parameter.is_poisoned());
        EXPECT_EQ(parameter, destination->parameter_at(0));
    }

    TEST(JitF64BoxSimplification, KeepsPreheaderBoxOutsideLoop)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *loop = builder.emplace_block();
        Block *exit = builder.emplace_block();
        builder.set_loop_depth(loop, 1);
        ParameterF64Instruction input =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(input));
        std::array<ProgramValueRef, 1> initial = {ProgramValueRef(box)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, loop, initial));
        ParameterInstruction value =
            builder.emplace_parameter<ParameterInstruction>(loop);
        std::array<ProgramValueRef, 1> forwarded = {ProgramValueRef(value)};
        ConstInstruction none =
            builder.emplace_instruction<ConstInstruction>(loop, Value::None());
        IsComparisonInstruction check =
            builder.emplace_instruction<IsComparisonInstruction>(
                loop, IsComparisonSubkind::Is, TaggedValueRef(value),
                TaggedValueRef(none));
        builder.emplace_instruction<ConditionalBranchInstruction>(
            loop, TaggedValueRef(check),
            builder.make_block_edge(loop, loop, forwarded),
            builder.make_block_edge(loop, exit, forwarded));
        ParameterInstruction result =
            builder.emplace_parameter<ParameterInstruction>(exit);
        builder.emplace_instruction<BareReturnInstruction>(
            exit, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        EXPECT_EQ(InstructionKind::BoxF64, entry->instruction_at(0).kind());
        EXPECT_EQ(InstructionKind::Parameter, loop->parameter_at(0).kind());
        for(Instruction instruction: loop->instructions())
            EXPECT_NE(InstructionKind::BoxF64, instruction.kind());
    }

    TEST(JitF64BoxSimplification, ConvertsSameEdgeAliases)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *source = builder.emplace_block();
        Block *destination = builder.emplace_block();
        ParameterF64Instruction floating =
            builder.emplace_parameter<ParameterF64Instruction>(source);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            source, F64Ref(floating));
        std::array<ProgramValueRef, 2> arguments = {ProgramValueRef(box),
                                                    ProgramValueRef(box)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            source, builder.make_block_edge(source, destination, arguments));
        ParameterInstruction first =
            builder.emplace_parameter<ParameterInstruction>(destination);
        ParameterInstruction second =
            builder.emplace_parameter<ParameterInstruction>(destination);
        builder.emplace_instruction<BareReturnInstruction>(
            destination, TaggedValueRef(first));
        ControlFlowGraph *graph = builder.finalize();

        auto simplification = simplify_f64_boxing(session, *graph);
        ASSERT_TRUE(simplification);
        EXPECT_TRUE(std::move(simplification).value());
        EXPECT_TRUE(first.is_poisoned());
        EXPECT_TRUE(second.is_poisoned());
        for(ProgramValueRef argument:
            destination->predecessor_edges()[0]->arguments())
            EXPECT_EQ(floating.id(), argument.instruction_id());
    }

    TEST(JitF64BoxSimplification, AllowsBoxOnMutuallyExclusiveEdges)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *source = builder.emplace_block();
        Block *first = builder.emplace_block();
        Block *second = builder.emplace_block();
        ParameterInstruction condition =
            builder.emplace_parameter<ParameterInstruction>(source);
        ParameterF64Instruction floating =
            builder.emplace_parameter<ParameterF64Instruction>(source);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            source, F64Ref(floating));
        std::array<ProgramValueRef, 1> first_arguments = {ProgramValueRef(box)};
        std::array<ProgramValueRef, 1> second_arguments = {
            ProgramValueRef(box)};
        BlockEdge *first_edge =
            builder.make_block_edge(source, first, first_arguments);
        BlockEdge *second_edge =
            builder.make_block_edge(source, second, second_arguments);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            source, TaggedValueRef(condition), first_edge, second_edge);
        ParameterInstruction first_parameter =
            builder.emplace_parameter<ParameterInstruction>(first);
        builder.emplace_instruction<BareReturnInstruction>(
            first, TaggedValueRef(first_parameter));
        ParameterInstruction second_parameter =
            builder.emplace_parameter<ParameterInstruction>(second);
        builder.emplace_instruction<BareReturnInstruction>(
            second, TaggedValueRef(second_parameter));
        ControlFlowGraph *graph = builder.finalize();

        auto simplification = simplify_f64_boxing(session, *graph);

        ASSERT_TRUE(simplification);
        EXPECT_TRUE(std::move(simplification).value());
        EXPECT_TRUE(first_parameter.is_poisoned());
        EXPECT_TRUE(second_parameter.is_poisoned());
        EXPECT_EQ(
            floating.id(),
            first->predecessor_edges()[0]->arguments()[0].instruction_id());
        EXPECT_EQ(
            floating.id(),
            second->predecessor_edges()[0]->arguments()[0].instruction_id());
        ASSERT_EQ(2u, first->instructions().size());
        ASSERT_EQ(2u, second->instructions().size());
        EXPECT_NE(first->instruction_at(0).id(),
                  second->instruction_at(0).id());
    }

    TEST(JitF64BoxSimplification, CarriesExactConstantAndBoxedBackedgeAsRawBits)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation_scope(context.thread());
        for(uint64_t bits: {0x8000000000000000ULL, 0x7ff8000000000042ULL})
        {
            StackRoot<TValue<Float>> initial(
                context.thread(), context.thread()->make_object_value<Float>(
                                      std::bit_cast<double>(bits)));
            CompilationSession session{*context.thread()};
            auto builder = GraphBuilder::core(session);
            Block *entry = builder.emplace_block();
            Block *loop = builder.emplace_block();
            builder.set_loop_depth(loop, 1);
            Value retained = builder.retain_and_pin_value(initial.raw_value());
            ConstInstruction constant =
                builder.emplace_instruction<ConstInstruction>(entry, retained);
            std::array<ProgramValueRef, 1> entry_args = {
                ProgramValueRef(constant)};
            builder.emplace_instruction<UnconditionalBranchInstruction>(
                entry, builder.make_block_edge(entry, loop, entry_args));
            ParameterInstruction current =
                builder.emplace_parameter<ParameterInstruction>(loop);
            SnapshotInstruction snapshot =
                builder.emplace_instruction<SnapshotInstruction>(
                    loop, std::span<const ProgramValueRef>{},
                    BytecodePCOffset{7});
            ShapeOnlyGuardInstruction guard =
                builder.emplace_instruction<ShapeOnlyGuardInstruction>(
                    loop, TaggedValueRef(current), SnapshotRef(snapshot),
                    context.vm().float_class()->get_instance_root_shape());
            UnboxF64Instruction raw =
                builder.emplace_instruction<UnboxF64Instruction>(
                    loop, TaggedValueRef(guard));
            NegF64Instruction next =
                builder.emplace_instruction<NegF64Instruction>(loop,
                                                               F64Ref(raw));
            BoxF64Instruction boxed =
                builder.emplace_instruction<BoxF64Instruction>(loop,
                                                               F64Ref(next));
            std::array<ProgramValueRef, 1> args = {ProgramValueRef(boxed)};
            Block *exit = builder.emplace_block();
            BinaryComparisonF64Instruction condition =
                builder.emplace_instruction<BinaryComparisonF64Instruction>(
                    loop, BinaryComparisonF64Subkind::LessF64, F64Ref(raw),
                    F64Ref(next));
            builder.emplace_instruction<ConditionalBranchInstruction>(
                loop, TaggedValueRef(condition),
                builder.make_block_edge(loop, loop, args),
                builder.make_block_edge(loop, exit, args));
            ParameterInstruction result =
                builder.emplace_parameter<ParameterInstruction>(exit);
            builder.emplace_instruction<BareReturnInstruction>(
                exit, TaggedValueRef(result));
            ControlFlowGraph *graph = builder.finalize();
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            ASSERT_EQ(1u, loop->parameters().size());
            ASSERT_EQ(InstructionKind::ParameterF64,
                      loop->parameter_at(0).kind());
            ASSERT_EQ(InstructionKind::ConstF64,
                      entry->instruction_at(0).kind());
            EXPECT_EQ(
                bits,
                entry->instruction_at(0).as<ConstF64Instruction>().bits());
            ASSERT_EQ(3u, loop->instructions().size());
            EXPECT_EQ(InstructionKind::NegF64, loop->instruction_at(0).kind());
            EXPECT_EQ(loop->parameter_at(0).id(), loop->instruction_at(0)
                                                      .as<NegF64Instruction>()
                                                      .source()
                                                      .instruction_id());
        }
    }

    TEST(JitF64BoxSimplification, RetainsBoxWithTaggedUse)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterF64Instruction source =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(source));
        UnboxF64Instruction unbox =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(box));
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(box));
        ControlFlowGraph *graph = builder.finalize();

        auto optimization = optimize_core_ir(session, *graph);

        ASSERT_TRUE(optimization);
        EXPECT_TRUE(std::move(optimization).value());
        EXPECT_FALSE(box.is_poisoned());
        EXPECT_TRUE(unbox.is_poisoned());
        ASSERT_EQ(2u, entry->instructions().size());
        EXPECT_EQ(box.id(), entry->instruction_at(0).id());
        EXPECT_EQ(box.id(), entry->instruction_at(1)
                                .as<BareReturnInstruction>()
                                .return_value()
                                .instruction_id());
    }

    TEST(JitF64BoxSimplification, RetainsUnboxOfOtherDefinition)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction source =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterF64Instruction rhs =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        UnboxF64Instruction unbox =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(source));
        BinaryArithmeticF64Instruction add =
            builder.emplace_instruction<BinaryArithmeticF64Instruction>(
                entry, BinaryArithmeticF64Subkind::AddF64, F64Ref(unbox),
                F64Ref(rhs));
        BoxF64Instruction result =
            builder.emplace_instruction<BoxF64Instruction>(entry, F64Ref(add));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        auto simplification = simplify_f64_boxing(session, *graph);

        ASSERT_TRUE(simplification);
        EXPECT_FALSE(std::move(simplification).value());
        EXPECT_FALSE(unbox.is_poisoned());
        ASSERT_EQ(4u, entry->instructions().size());
        EXPECT_EQ(unbox.id(), entry->instruction_at(0).id());
    }

}  // namespace cl::jit
