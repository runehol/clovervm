#include "jit/ir_print.h"

#include "jit/aarch64_allocation_constraints.h"
#include "jit/compilation_session.h"
#include "jit/emission_assignments.h"
#include "jit/graph_builder.h"
#include "jit/instruction.h"
#include "jit/regalloc/allocator.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        Value test_trusted_binary_handler(ThreadState *, Value lhs, Value)
        {
            return lhs;
        }

        Value test_trusted_unary_handler(ThreadState *, Value value)
        {
            return value;
        }
    }  // namespace

    TEST(JitIRPrint, PrintsDenseValuesAndPositionalOperands)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef constant(builder.emplace_instruction<ConstInstruction>(
            entry, Value::from_smi(7)));
        TaggedValueRef result(builder.emplace_instruction<AndSMIInstruction>(
            entry, parameter, constant));
        builder.emplace_instruction<BareReturnInstruction>(entry, result);
        ControlFlowGraph *graph = builder.finalize();

        EXPECT_EQ("graph {\n"
                  "bb0(%0):\n"
                  "  %1 = const {constant = 7}\n"
                  "  %2 = and_smi %0, %1\n"
                  "  bare_return %2\n"
                  "}\n",
                  format_ir(*graph));
        EXPECT_EQ("%2 = and_smi %0, %1",
                  format_instruction(*graph, graph->storage()->instruction(
                                                 result.instruction_id())));
        EXPECT_EQ(format_ir(*graph), fmt::format("{}", *graph));
    }

    TEST(JitIRPrint, PrintsMachineCopiesWithExplicitLocations)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Machine);
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        PhysicalRegister src(RegisterClass::GPR, 1);
        PhysicalRegister dst(RegisterClass::GPR, 2);
        PhysicalRegister fp(RegisterClass::SIMD, 3);
        StackLocation spill(StackLocationKind::SpillSlot, -17);
        builder.emplace_instruction<RegisterMoveInstruction>(entry, dst, src);
        builder.emplace_instruction<RegisterLoadStackInstruction>(entry, spill,
                                                                  fp);
        builder.emplace_instruction<RegisterStoreStackInstruction>(entry, spill,
                                                                   fp);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));

        EXPECT_EQ("graph {\n"
                  "bb0(%0):\n"
                  "  x2 = mov x1\n"
                  "  v3 = load spill_slot(-17)\n"
                  "  spill_slot(-17) = store v3\n"
                  "  bare_return %0\n"
                  "}\n",
                  format_ir(*builder.finalize()));
    }

    TEST(JitIRPrint, AnnotatesRepeatedCallArgumentByOccurrence)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{TaggedValueRef(value), TaggedValueRef(value)};
        auto call = builder.emplace_instruction<TrustedHandlerCallInstruction>(
            entry, args,
            erase_trusted_handler_target(test_trusted_binary_handler));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        ControlFlowGraph *graph = builder.finalize();
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(
                session, *graph, make_aarch64_allocation_constraints(*graph));
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        EXPECT_EQ("graph {\n"
                  "bb0(%0@x0):\n"
                  "  x1 = mov x0\n"
                  "  x2 = mov x0\n"
                  "  %1@x0 = trusted_handler_call [%0@x1, %0@x2] "
                  "{handler = <trusted_handler>}\n"
                  "  bare_return %1@x0\n"
                  "}\n",
                  format_ir(*output.graph, assignments));
    }

    TEST(JitIRPrint, AnnotatesRebuiltConditionButKeepsEdgeArgumentsSymbolic)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        auto input = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{ProgramValueRef(input)};
        BlockEdge *yes = builder.make_block_edge(entry, target, args);
        BlockEdge *no = builder.make_block_edge(entry, target, args);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(input), yes, no);
        auto result = builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();
        AllocationConstraints platform =
            make_aarch64_allocation_constraints(*graph);
        std::vector<InstructionAllocationConstraints> overrides =
            platform.instruction_overrides();
        overrides.emplace_back(
            branch, std::vector<ProgramValueUseConstraint>{
                        {branch.condition_operand_index, AccessTiming::Early,
                         LocationRequirement::fixed(
                             PhysicalLocation::reg({RegisterClass::GPR, 1}))}});
        // Require the copies on the edges, before the shared target.
        overrides.emplace_back(
            result, std::vector<ProgramValueUseConstraint>{},
            ResultConstraint{AccessTiming::Late,
                             LocationRequirement::fixed(PhysicalLocation::reg(
                                 {RegisterClass::GPR, 0}))});
        AllocationConstraints constraints(platform.target(),
                                          std::move(overrides));
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        EXPECT_EQ(
            "graph {\n"
            "bb0(%0@x0):\n"
            "  x1 = mov x0\n"
            "  cond_br %0@x1 {true_edge = bb2(%0), false_edge = bb3(%0)}\n"
            "\n"
            "bb1(%1@x0):\n"
            "  bare_return %1@x0\n"
            "\n"
            "bb2:\n"
            "  x0 = mov x1\n"
            "  br {edge = bb1}\n"
            "\n"
            "bb3:\n"
            "  x0 = mov x1\n"
            "  br {edge = bb1}\n"
            "}\n",
            format_ir(*output.graph, assignments));
    }

    TEST(JitIRPrint, AnnotatesSpilledExitInputAfterFixedGuardOperand)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto checked = builder.emplace_parameter<ParameterInstruction>(entry);
        auto saved = builder.emplace_parameter<ParameterInstruction>(entry);
        auto parameter = builder.make_instruction<ParameterInstruction>();
        std::array captured{ProgramValueRef(parameter)};
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            captured, BytecodePCOffset{0});
        std::array params{parameter.id()};
        std::array body{exit.id()};
        SideExitRegionId region =
            builder.make_side_exit_region(params, body)->id();
        std::array args{ProgramValueRef(saved)};
        auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(checked), args, TaggedValueClass::smi(),
                region);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(saved));
        ControlFlowGraph *graph = builder.finalize();

        // Clobber all GPRs at Late. The guard reads its input at Early,
        // while the side exit must recover the saved value from a spill.
        const AllocationConstraints platform =
            make_aarch64_allocation_constraints(*graph);
        std::vector<InstructionAllocationConstraints> overrides =
            platform.instruction_overrides();
        for(auto &constraint: overrides)
        {
            if(constraint.instruction_id() == guard.id())
                constraint = InstructionAllocationConstraints(
                    guard, constraint.input_overrides(),
                    constraint.result_override(), constraint.temporaries(),
                    platform.target()
                        .register_class(RegisterClass::GPR)
                        .members());
        }
        AllocationConstraints constraints(platform.target(),
                                          std::move(overrides));
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto &assignments = output.assignments;
        EXPECT_EQ("graph {\n"
                  "bb0(%0@x0, %1@x1):\n"
                  "  spill_slot(-8) = store x1\n"
                  "  %2 = inline_tag_guard_with_side_exit %0@x0, "
                  "[%1@spill_slot(-8)] "
                  "{expected_class = smi, side_exit_region = sr0}\n"
                  "  x0 = load spill_slot(-8)\n"
                  "  bare_return %1@x0\n"
                  "}\n",
                  format_ir(*output.graph, assignments));
    }

    TEST(JitIRPrint, PrintsTaggedValueClassBySemanticName)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef value(
            builder.emplace_parameter<ParameterInstruction>(entry));
        SnapshotRef snapshot(builder.emplace_instruction<SnapshotInstruction>(
            entry, std::span<const ProgramValueRef>{}, BytecodePCOffset{7}));
        InlineTagGuardInstruction guard =
            builder.emplace_instruction<InlineTagGuardInstruction>(
                entry, value, snapshot, TaggedValueClass::any_inline());
        InlineTagGuardInstruction general_guard =
            builder.emplace_instruction<InlineTagGuardInstruction>(
                entry, TaggedValueRef(guard), snapshot,
                TaggedValueClass::masked_nonzero(uint8_t(value_boolean_tag)));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(general_guard));
        ControlFlowGraph *graph = builder.finalize();

        EXPECT_EQ("%2 = inline_tag_guard %0, %1 "
                  "{expected_class = any_inline}",
                  format_instruction(*graph, guard));
        EXPECT_EQ("%3 = inline_tag_guard %2, %1 "
                  "{expected_class = masked_nonzero(mask=0x4)}",
                  format_instruction(*graph, general_guard));
    }

    TEST(JitIRPrint, HidesTrustedHandlerAddresses)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        TaggedValueRef value(
            builder.emplace_parameter<ParameterInstruction>(entry));
        std::array<TaggedValueRef, 1> arguments = {value};
        TrustedHandlerCallInstruction call =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, arguments,
                erase_trusted_handler_target(test_trusted_unary_handler));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        ControlFlowGraph *graph = builder.finalize();

        EXPECT_EQ("%1 = trusted_handler_call [%0] "
                  "{handler = <trusted_handler>}",
                  format_instruction(*graph, call));
    }

    TEST(JitIRPrint, SegmentsSnapshotsAndNamesEdgeAttributes)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        Block *join = builder.emplace_block();
        builder.set_loop_depth(join, 2);

        TaggedValueRef condition(builder.emplace_instruction<ConstInstruction>(
            entry, Value::True()));
        TaggedValueRef value(builder.emplace_instruction<ConstInstruction>(
            entry, Value::from_smi(1)));
        std::array<ProgramValueRef, 2> captured = {condition, value};
        SnapshotRef snapshot(builder.emplace_instruction<SnapshotInstruction>(
            entry, std::span<const ProgramValueRef>(captured),
            BytecodePCOffset{7}));
        (void)snapshot;

        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(join));
        std::array<ProgramValueRef, 1> true_arguments = {value};
        std::array<ProgramValueRef, 1> false_arguments = {condition};
        BlockEdge *true_edge = builder.make_block_edge(
            entry, join, std::span<const ProgramValueRef>(true_arguments));
        BlockEdge *false_edge = builder.make_block_edge(
            entry, join, std::span<const ProgramValueRef>(false_arguments));
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, condition, true_edge, false_edge);
        builder.emplace_instruction<BareReturnInstruction>(join, parameter);
        ControlFlowGraph *graph = builder.finalize();

        EXPECT_EQ("graph {\n"
                  "bb0:\n"
                  "  %0 = const {constant = true}\n"
                  "  %1 = const {constant = 1}\n"
                  "  %2 = snapshot [%0, %1] {resume_pc_offset = 7}\n"
                  "  cond_br %0 {true_edge = bb1(%1), false_edge = bb1(%0)}\n"
                  "\n"
                  "bb1(%3) {loop_depth = 2}:\n"
                  "  bare_return %3\n"
                  "}\n",
                  format_ir(*graph));
    }

    TEST(JitIRPrint, PrintsVariadicCallsAndNonDefaultBlockParameterTypes)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();

        TaggedValueRef callable(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef argument(
            builder.emplace_parameter<ParameterInstruction>(entry));
        F64Ref f64(builder.emplace_parameter<ParameterF64Instruction>(entry));
        PointerRef pointer(
            builder.emplace_parameter<ParameterPointerInstruction>(entry));
        (void)pointer;

        std::array<ProgramValueRef, 2> captured = {callable, argument};
        SnapshotRef snapshot(builder.emplace_instruction<SnapshotInstruction>(
            entry, std::span<const ProgramValueRef>(captured),
            BytecodePCOffset{9}));
        std::array<TaggedValueRef, 1> arguments = {argument};
        builder.emplace_instruction<PythonCallInstruction>(
            entry, callable, snapshot,
            std::span<const TaggedValueRef>(arguments), BytecodePCOffset{11});
        F64Ref sum(
            builder.emplace_instruction<AddF64Instruction>(entry, f64, f64));
        TaggedValueRef boxed(
            builder.emplace_instruction<BoxF64Instruction>(entry, sum));
        builder.emplace_instruction<BareReturnInstruction>(entry, boxed);
        ControlFlowGraph *graph = builder.finalize();

        EXPECT_EQ("graph {\n"
                  "bb0(%0, %1, %2: f64, %3: ptr):\n"
                  "  %4 = snapshot [%0, %1] {resume_pc_offset = 9}\n"
                  "  %5 = python_call %0, %4, [%1] "
                  "{interpreter_return_pc_offset = 11}\n"
                  "  %6 = add_f64 %2, %2\n"
                  "  %7 = box_f64 %6\n"
                  "  bare_return %7\n"
                  "}\n",
                  format_ir(*graph));
    }

    TEST(JitIRPrint, PrintsTheBytecodeStateOrderOnTheGraph)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 0;
        code_object->n_locals = 2;
        code_object->n_temporaries = 1;

        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code_object));
        Block *entry = builder.emplace_block();
        TaggedValueRef none(builder.emplace_instruction<ConstInstruction>(
            entry, Value::None()));
        builder.emplace_instruction<BareReturnInstruction>(entry, none);
        ControlFlowGraph *graph = builder.finalize();

        EXPECT_EQ("graph state(acc, thread, fp[3..-3]) {\n"
                  "bb0:\n"
                  "  %0 = const {constant = none}\n"
                  "  bare_return %0\n"
                  "}\n",
                  format_ir(*graph));
    }

    TEST(JitIRPrint, PrintsF64ConstantsAsExactBits)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ConstF64Instruction constant =
            builder.emplace_instruction<ConstF64Instruction>(
                entry, uint64_t{0x3ff8000000000000});
        BoxF64Instruction boxed =
            builder.emplace_instruction<BoxF64Instruction>(entry,
                                                           F64Ref(constant));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(boxed));
        ControlFlowGraph *graph = builder.finalize();

        EXPECT_EQ("graph {\n"
                  "bb0:\n"
                  "  %0 = const_f64 {bits = 1.5 (0x3ff8000000000000)}\n"
                  "  %1 = box_f64 %0\n"
                  "  bare_return %1\n"
                  "}\n",
                  format_ir(*graph));
    }

}  // namespace cl::jit
