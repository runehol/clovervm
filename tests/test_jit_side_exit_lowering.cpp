#include "jit/machine_ssa_lowering.h"

#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit_managed_call_test_support.h"
#include "object_model/object.h"
#include "object_model/overflow_slots.h"
#include "object_model/validity_cell.h"
#include "runtime/trusted_handler.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>

namespace cl::jit
{
    namespace
    {
        template <typename Owner> void check_side_exit_accessors(Owner owner)
        {
            const Instruction instruction = owner;
            ASSERT_TRUE(instruction.has_side_exit());
            EXPECT_EQ(owner.side_exit_region(), instruction.side_exit_region());
            const auto expected = owner.side_exit_arguments();
            const auto actual = instruction.side_exit_arguments();
            ASSERT_EQ(expected.size(), actual.size());
            for(size_t i = 0; i < expected.size(); ++i)
                EXPECT_EQ(expected[i].instruction_id(),
                          actual[i].instruction_id());
        }
    }  // namespace

    TEST(JitSideExitLowering, RecognizesSideExitWithNoRecoveryArguments)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        auto value = builder.make_instruction<ParameterInstruction>();
        const Instruction guard =
            builder.make_instruction<InlineTagGuardWithSideExitInstruction>(
                TaggedValueRef(value), std::span<const ProgramValueRef>{},
                TaggedValueClass::smi(), SideExitRegionId(17));
        EXPECT_FALSE(value.has_side_exit());
        ASSERT_TRUE(guard.has_side_exit());
        EXPECT_EQ(SideExitRegionId(17), guard.side_exit_region());
        EXPECT_TRUE(guard.side_exit_arguments().empty());
    }

    TEST(JitMachineSSALowering, SlotLoadsUsePhysicalIndicesAndStorageBases)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto owner = builder.emplace_parameter<ParameterInstruction>(entry);
        auto object = builder.emplace_instruction<LoadInlineSlotInstruction>(
            entry, TaggedValueRef(owner), 2u);
        auto storage =
            builder.emplace_instruction<LoadOverflowStorageInstruction>(
                entry, TaggedValueRef(object));
        auto value = builder.emplace_instruction<LoadOverflowSlotInstruction>(
            entry, TaggedValueRef(storage), 1u << 29);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        auto *graph = builder.finalize();
        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_EQ(4u, entry->instructions().size());
        auto first = entry->instruction_at(0).as<LoadTaggedValueInstruction>();
        auto second = entry->instruction_at(1).as<LoadTaggedValueInstruction>();
        auto third = entry->instruction_at(2).as<LoadTaggedValueInstruction>();
        EXPECT_EQ(sizeof(InlineSlotObject) + 2 * sizeof(Value),
                  first.byte_offset());
        EXPECT_EQ(first.id(), second.base().instruction_id());
        EXPECT_EQ(CL_OFFSETOF(Object, overflow_storage), second.byte_offset());
        EXPECT_EQ(second.id(), third.base().instruction_id());
        EXPECT_EQ(OverflowSlots::slots_offset() + (1ULL << 32),
                  third.byte_offset());
    }

    TEST(JitMachineSSALowering, SlotStoresUsePhysicalIndicesAndStorageBases)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef owner(
            builder.emplace_parameter<ParameterInstruction>(entry));
        TaggedValueRef value(
            builder.emplace_parameter<ParameterInstruction>(entry));
        builder.emplace_instruction<StoreInlineSlotInstruction>(entry, owner,
                                                                value, 2u);
        auto storage =
            builder.emplace_instruction<LoadOverflowStorageInstruction>(entry,
                                                                        owner);
        builder.emplace_instruction<StoreOverflowSlotInstruction>(
            entry, TaggedValueRef(storage), value, 1u << 29);
        builder.emplace_instruction<BareReturnInstruction>(entry, value);
        auto *graph = builder.finalize();
        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_EQ(4u, entry->instructions().size());
        auto first = entry->instruction_at(0).as<StoreTaggedValueInstruction>();
        auto second =
            entry->instruction_at(2).as<StoreTaggedValueInstruction>();
        EXPECT_EQ(owner.instruction_id(), first.base().instruction_id());
        EXPECT_EQ(sizeof(InlineSlotObject) + 2 * sizeof(Value),
                  first.byte_offset());
        EXPECT_EQ(entry->instruction_at(1).id(),
                  second.base().instruction_id());
        EXPECT_EQ(OverflowSlots::slots_offset() + (1ULL << 32),
                  second.byte_offset());
        for(auto store: {first, second})
        {
            EXPECT_EQ(value.instruction_id(), store.value().instruction_id());
            EXPECT_EQ(EffectProfile::MutateExistingObjects, store.effects());
        }
    }

    TEST(JitMachineSSALowering, NativeCallGetsItsOwnMapAndRewritesResultUses)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto target = erase_trusted_handler_target(
            +[](ThreadState *, Value first, Value) { return first; });
        std::array args{TaggedValueRef(b), TaggedValueRef(a)};
        auto call = builder.emplace_instruction<NativeCallInstruction>(
            entry, args,
            NativeCallTarget{target, TrustedHandlerEffects::MayEnterSafepoint});
        // A collecting helper that cannot call Python needs no entry poll.
        builder.emplace_instruction<PollInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        auto *graph = builder.finalize();
        EXPECT_TRUE(call.may_enter_safepoint());
        EXPECT_FALSE(call.has_reference_map());
        EXPECT_EQ(EffectProfile::None, NativeCallInstruction::MustEffects);
        EXPECT_EQ(EffectProfile::MayEnterSafepoint, call.effects());

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_EQ(3u, entry->instructions().size());
        ASSERT_EQ(2u, graph->reference_map_count());
        EXPECT_EQ(ReferenceMapId(1),
                  entry->instruction_at(1).reference_map_id());
        ASSERT_EQ(InstructionKind::NativeCallWithRefMap,
                  entry->instruction_at(0).kind());
        auto lowered =
            entry->instruction_at(0).as<NativeCallWithRefMapInstruction>();
        EXPECT_EQ(ReferenceMapId(0), lowered.reference_map_id());
        EXPECT_TRUE(graph->reference_map(lowered.reference_map_id()).empty());
        EXPECT_EQ(EffectProfile::MayEnterSafepoint,
                  NativeCallWithRefMapInstruction::MustEffects);
        EXPECT_EQ(NativeCallInstruction::MayEffects,
                  NativeCallWithRefMapInstruction::MayEffects);
        EXPECT_EQ(EffectProfile::MayEnterSafepoint, lowered.effects());
        EXPECT_EQ(target, lowered.target().function);
        EXPECT_EQ(TrustedHandlerEffects::MayEnterSafepoint,
                  lowered.target().effects);
        ASSERT_EQ(2u, lowered.arguments().size());
        EXPECT_EQ(b.id(), lowered.arguments()[0].instruction_id());
        EXPECT_EQ(a.id(), lowered.arguments()[1].instruction_id());
        auto ret = entry->instruction_at(2).as<BareReturnInstruction>();
        EXPECT_EQ(lowered.id(), ret.return_value().instruction_id());
    }

    TEST(JitMachineSSALowering, ManagedCallsGetDistinctMapsAndRewriteUses)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto function = builder.emplace_parameter<ParameterInstruction>(entry);
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto plain = builder.emplace_instruction<DirectManagedCallInstruction>(
            entry, TaggedValueRef(function), std::span<const TaggedValueRef>{},
            target.get(), BytecodePCOffset{17});
        std::array args{TaggedValueRef(value), TaggedValueRef(plain)};
        auto call = builder.emplace_instruction<IndirectManagedCallInstruction>(
            entry, TaggedValueRef(function), TaggedValueRef(function), args,
            BytecodePCOffset{37});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        auto *graph = builder.finalize();

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_EQ(4u, entry->instructions().size());
        EXPECT_EQ(InstructionKind::PollWithRefMap,
                  entry->instruction_at(0).kind());
        ASSERT_EQ(3u, graph->reference_map_count());
        for(uint32_t i = 0; i < 3; ++i)
        {
            Instruction mapped = entry->instruction_at(i);
            ASSERT_TRUE(mapped.has_reference_map());
            EXPECT_EQ(ReferenceMapId(i), mapped.reference_map_id());
            EXPECT_TRUE(
                graph->reference_map(mapped.reference_map_id()).empty());
            EXPECT_TRUE(mapped.may_enter_safepoint());
        }
        auto first = entry->instruction_at(1)
                         .as<DirectManagedCallWithRefMapInstruction>();
        EXPECT_TRUE(first.arguments().empty());
        EXPECT_EQ(target.get(), first.compiled_target());
        EXPECT_EQ(17u, first.interpreter_return_pc_offset());
        auto second = entry->instruction_at(2)
                          .as<IndirectManagedCallWithRefMapInstruction>();
        EXPECT_EQ(37u, second.interpreter_return_pc_offset());
        EXPECT_EQ(function.id(), second.function().instruction_id());
        ASSERT_EQ(2u, second.arguments().size());
        EXPECT_EQ(value.id(), second.arguments()[0].instruction_id());
        EXPECT_EQ(first.id(), second.arguments()[1].instruction_id());
        auto ret = entry->instruction_at(3).as<BareReturnInstruction>();
        EXPECT_EQ(second.id(), ret.return_value().instruction_id());
    }

    TEST(JitMachineSSALowering, PollsAtEntryForCallInSuccessor)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *body = builder.emplace_block();
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, body, {}));
        auto value =
            builder.emplace_instruction<ConstInstruction>(body, Value::None());
        auto call = builder.emplace_instruction<NativeCallInstruction>(
            body, std::array{TaggedValueRef(value)},
            NativeCallTarget{
                erase_trusted_handler_target(
                    +[](ThreadState *, Value input) { return input; }),
                TrustedHandlerEffects::MayEnterSafepoint |
                    TrustedHandlerEffects::Allocate |
                    TrustedHandlerEffects::CallPython |
                    TrustedHandlerEffects::MutateExistingObjects});
        builder.emplace_instruction<BareReturnInstruction>(
            body, TaggedValueRef(call));
        auto *graph = builder.finalize();
        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_EQ(2u, entry->instructions().size());
        EXPECT_EQ(InstructionKind::PollWithRefMap,
                  entry->instruction_at(0).kind());
        ASSERT_EQ(3u, body->instructions().size());
        EXPECT_EQ(InstructionKind::NativeCallWithRefMap,
                  body->instruction_at(1).kind());
        EXPECT_EQ(InstructionKind::BareReturn, body->instruction_at(2).kind());
    }

    TEST(JitMachineSSALowering, BoxingAndBoundedHelperNeedNoEntryPoll)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterF64Instruction>(entry);
        auto box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(value));
        auto call = builder.emplace_instruction<NativeCallInstruction>(
            entry, std::array{TaggedValueRef(box)},
            NativeCallTarget{
                erase_trusted_handler_target(
                    +[](ThreadState *, Value input) { return input; }),
                TrustedHandlerEffects::MayRaise});
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        auto *graph = builder.finalize();
        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        EXPECT_EQ(0u, graph->reference_map_count());
        ASSERT_EQ(3u, entry->instructions().size());
        auto lowered =
            entry->instruction_at(1).as<NoSafepointCallInstruction>();
        EXPECT_EQ(EffectProfile::MayRaise, lowered.effects());
        EXPECT_EQ(lowered.id(), entry->instruction_at(2)
                                    .as<BareReturnInstruction>()
                                    .return_value()
                                    .instruction_id());
    }

    TEST(JitMachineSSALowering, AdvancesGraphWithoutSideExits)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        BareReturnInstruction result =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        EXPECT_EQ(IRLevel::MachineSSA, graph->ir_level());
        ASSERT_EQ(1u, entry->instructions().size());
        EXPECT_EQ(result.id(), entry->instruction_at(0).id());
    }

    TEST(JitSideExitLowering,
         ClonesSunkInstructionsInProgramOrderAndBindsTheirInputs)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterF64Instruction first =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterF64Instruction second =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction first_box =
            builder.emplace_instruction<BoxF64Instruction>(entry,
                                                           F64Ref(first));
        BoxF64Instruction second_box =
            builder.emplace_instruction<BoxF64Instruction>(entry,
                                                           F64Ref(second));
        std::array<ProgramValueRef, 3> captured = {ProgramValueRef(second_box),
                                                   ProgramValueRef(first_box),
                                                   ProgramValueRef(second_box)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{17});
        ResumeInInterpreterInstruction old_owner =
            builder.emplace_instruction<ResumeInInterpreterInstruction>(
                entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();

        auto lowered = lower_to_machine_ssa(session, *graph);

        ASSERT_TRUE(lowered);
        EXPECT_EQ(IRLevel::MachineSSA, graph->ir_level());
        ASSERT_EQ(1u, entry->instructions().size());
        auto owner = entry->instruction_at(0)
                         .as<ResumeInInterpreterWithSideExitInstruction>();
        check_side_exit_accessors(owner);
        EXPECT_TRUE(old_owner.is_poisoned());
        EXPECT_TRUE(first_box.is_poisoned());
        EXPECT_TRUE(second_box.is_poisoned());
        EXPECT_TRUE(snapshot.is_poisoned());

        ASSERT_EQ(2u, owner.side_exit_arguments().size());
        EXPECT_EQ(first.id(), owner.side_exit_arguments()[0].instruction_id());
        EXPECT_EQ(second.id(), owner.side_exit_arguments()[1].instruction_id());

        const SideExitRegion &region =
            session.storage()->side_exit_region(owner.side_exit_region());
        ASSERT_EQ(2u, region.parameter_ids().size());
        ASSERT_EQ(3u, region.instruction_ids().size());
        EXPECT_NE(first_box.id(), region.instruction_ids()[0]);
        EXPECT_NE(second_box.id(), region.instruction_ids()[1]);
        EXPECT_NE(snapshot.id(), region.instruction_ids()[2]);
        EXPECT_EQ(InstructionKind::BoxF64, region.instruction_at(0).kind());
        EXPECT_EQ(InstructionKind::BoxF64, region.instruction_at(1).kind());
        EXPECT_EQ(InstructionKind::ExitToInterpreter,
                  region.instruction_at(2).kind());
    }

    TEST(JitSideExitLowering, KeepsSnapshotOnlyMoveAsSideExitArgument)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        MovInstruction move = builder.emplace_instruction<MovInstruction>(
            entry, TaggedValueRef(parameter));
        std::array captured = {ProgramValueRef(move)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{19});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_EQ(2u, entry->instructions().size());
        EXPECT_EQ(move.id(), entry->instruction_at(0).id());
        auto owner = entry->instruction_at(1)
                         .as<ResumeInInterpreterWithSideExitInstruction>();
        ASSERT_EQ(1u, owner.side_exit_arguments().size());
        EXPECT_EQ(move.id(), owner.side_exit_arguments()[0].instruction_id());
    }

    TEST(JitSideExitLowering, DoesNotSelectBoxF64WithAnExecutableUse)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterF64Instruction parameter =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(parameter));
        builder.emplace_instruction<UnboxF64Instruction>(entry,
                                                         TaggedValueRef(box));
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(box)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{21});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        EXPECT_TRUE(snapshot.is_poisoned());
        EXPECT_EQ(box.id(), entry->instruction_at(0).id());
    }

    TEST(JitSideExitLowering, DoesNotSelectUnusedBoxF64)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterF64Instruction floating =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterInstruction result =
            builder.emplace_parameter<ParameterInstruction>(entry);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(floating));
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(result)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{22});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        EXPECT_TRUE(snapshot.is_poisoned());
        EXPECT_EQ(box.id(), entry->instruction_at(0).id());
    }

    TEST(JitSideExitLowering, DoesNotSelectBoxF64UsedByABlockEdge)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        ParameterF64Instruction floating =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterInstruction guarded =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction result =
            builder.emplace_parameter<ParameterInstruction>(exit);
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(floating));
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(box)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{22});
        builder.emplace_instruction<InlineTagGuardInstruction>(
            entry, TaggedValueRef(guarded), SnapshotRef(snapshot),
            TaggedValueClass::smi());
        std::array<ProgramValueRef, 1> edge_arguments = {ProgramValueRef(box)};
        BlockEdge *edge = builder.make_block_edge(entry, exit, edge_arguments);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        builder.emplace_instruction<BareReturnInstruction>(
            exit, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        EXPECT_TRUE(snapshot.is_poisoned());
        EXPECT_EQ(box.id(), entry->instruction_at(0).id());
    }

    TEST(JitSideExitLowering, ReplacesInlineTagGuardAndRewritesItsResultUses)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(parameter)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{31});
        InlineTagGuardInstruction guard =
            builder.emplace_instruction<InlineTagGuardInstruction>(
                entry, TaggedValueRef(parameter), SnapshotRef(snapshot),
                TaggedValueClass::smi_or_boolean());
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(guard));
        ControlFlowGraph *graph = builder.finalize();

        auto lowered = lower_to_machine_ssa(session, *graph);

        ASSERT_TRUE(lowered);
        EXPECT_EQ(IRLevel::MachineSSA, graph->ir_level());
        ASSERT_EQ(2u, entry->instructions().size());
        auto owner = entry->instruction_at(0)
                         .as<InlineTagGuardWithSideExitInstruction>();
        check_side_exit_accessors(owner);
        EXPECT_TRUE(guard.is_poisoned());
        EXPECT_TRUE(snapshot.is_poisoned());
        EXPECT_EQ(parameter.id(), owner.value().instruction_id());
        EXPECT_EQ(TaggedValueClass::smi_or_boolean(), owner.expected_class());
        ASSERT_EQ(1u, owner.side_exit_arguments().size());
        EXPECT_EQ(parameter.id(),
                  owner.side_exit_arguments()[0].instruction_id());

        BareReturnInstruction rewritten_return =
            entry->instruction_at(1).as<BareReturnInstruction>();
        EXPECT_TRUE(return_instruction.is_poisoned());
        EXPECT_EQ(owner.id(), rewritten_return.return_value().instruction_id());

        const SideExitRegion &region =
            session.storage()->side_exit_region(owner.side_exit_region());
        ASSERT_EQ(1u, region.parameter_ids().size());
        ASSERT_EQ(1u, region.instruction_ids().size());
        EXPECT_NE(snapshot.id(), region.instruction_ids()[0]);
        EXPECT_EQ(InstructionKind::ExitToInterpreter,
                  region.instruction_at(0).kind());
    }

    TEST(JitSideExitLowering, ValueGuardSeparatesInputsFromRecoveryArguments)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto actual = builder.emplace_parameter<ParameterInstruction>(entry);
        auto expected = builder.emplace_parameter<ParameterInstruction>(entry);
        auto saved = builder.emplace_parameter<ParameterInstruction>(entry);
        auto snapshot = builder.emplace_instruction<SnapshotInstruction>(
            entry, std::array{ProgramValueRef(saved)}, BytecodePCOffset{37});
        auto guard = builder.emplace_instruction<ValueGuardInstruction>(
            entry, TaggedValueRef(actual), TaggedValueRef(expected),
            SnapshotRef(snapshot));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(guard));
        ControlFlowGraph *graph = builder.finalize();

        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        auto lowered =
            entry->instruction_at(0).as<ValueGuardWithSideExitInstruction>();
        check_side_exit_accessors(lowered);
        EXPECT_EQ(actual.id(), lowered.actual().instruction_id());
        EXPECT_EQ(expected.id(), lowered.expected().instruction_id());
        ASSERT_EQ(1u, lowered.side_exit_arguments().size());
        EXPECT_EQ(saved.id(),
                  lowered.side_exit_arguments()[0].instruction_id());
        EXPECT_EQ(lowered.id(), entry->instruction_at(1)
                                    .as<BareReturnInstruction>()
                                    .return_value()
                                    .instruction_id());
    }

    TEST(JitSideExitLowering, ReplacesShapeAndValidityGuards)
    {
        test::VmTestContext vm;
        ThreadState::ActivationScope activation_scope(vm.thread());
        Shape *shape = vm.vm().str_instance_root_shape();
        ValidityCell *validity = vm.thread()->make_internal_raw<ValidityCell>(
            ValidityCellDependencyMutability::Mutable);

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(parameter)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{37});
        ShapeGuardInstruction pointer_and_shape_guard =
            builder.emplace_instruction<PointerAndShapeGuardInstruction>(
                entry, TaggedValueRef(parameter), SnapshotRef(snapshot), shape);
        ShapeGuardInstruction shape_only_guard =
            builder.emplace_instruction<ShapeOnlyGuardInstruction>(
                entry, TaggedValueRef(pointer_and_shape_guard),
                SnapshotRef(snapshot), shape);
        ValidityCellGuardInstruction validity_guard =
            builder.emplace_instruction<ValidityCellGuardInstruction>(
                entry, TaggedValueRef(shape_only_guard), SnapshotRef(snapshot),
                validity);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(validity_guard));
        ControlFlowGraph *graph = builder.finalize();

        auto lowered = lower_to_machine_ssa(session, *graph);

        ASSERT_TRUE(lowered);
        ASSERT_EQ(4u, entry->instructions().size());
        ShapeGuardWithSideExitInstruction lowered_pointer_and_shape =
            entry->instruction_at(0).as<ShapeGuardWithSideExitInstruction>();
        ShapeGuardWithSideExitInstruction lowered_shape_only =
            entry->instruction_at(1).as<ShapeGuardWithSideExitInstruction>();
        ValidityCellGuardWithSideExitInstruction lowered_validity =
            entry->instruction_at(2)
                .as<ValidityCellGuardWithSideExitInstruction>();
        check_side_exit_accessors(lowered_pointer_and_shape);
        check_side_exit_accessors(lowered_shape_only);
        check_side_exit_accessors(lowered_validity);
        EXPECT_EQ(shape, lowered_pointer_and_shape.expected_shape());
        EXPECT_EQ(
            ShapeGuardWithSideExitSubkind::PointerAndShapeGuardWithSideExit,
            lowered_pointer_and_shape.subkind());
        EXPECT_EQ(ShapeGuardWithSideExitSubkind::ShapeOnlyGuardWithSideExit,
                  lowered_shape_only.subkind());
        EXPECT_EQ(lowered_pointer_and_shape.id(),
                  lowered_shape_only.object().instruction_id());
        EXPECT_EQ(validity, lowered_validity.validity());
        EXPECT_EQ(lowered_shape_only.id(),
                  lowered_validity.value().instruction_id());
        EXPECT_EQ(lowered_pointer_and_shape.side_exit_region(),
                  lowered_shape_only.side_exit_region());
        EXPECT_EQ(lowered_shape_only.side_exit_region(),
                  lowered_validity.side_exit_region());
        EXPECT_EQ(lowered_validity.id(), entry->instruction_at(3)
                                             .as<BareReturnInstruction>()
                                             .return_value()
                                             .instruction_id());
        EXPECT_TRUE(pointer_and_shape_guard.is_poisoned());
        EXPECT_TRUE(shape_only_guard.is_poisoned());
        EXPECT_TRUE(validity_guard.is_poisoned());
        EXPECT_TRUE(return_instruction.is_poisoned());
    }

    TEST(JitSideExitLowering, ReplacesAddSMIAndRewritesItsResultUses)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(lhs)};
        SnapshotInstruction snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, captured, BytecodePCOffset{37});
        AddSMIInstruction add = builder.emplace_instruction<AddSMIInstruction>(
            entry, TaggedValueRef(lhs), TaggedValueRef(rhs),
            SnapshotRef(snapshot));
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(add));
        ControlFlowGraph *graph = builder.finalize();

        auto lowered = lower_to_machine_ssa(session, *graph);

        ASSERT_TRUE(lowered);
        EXPECT_EQ(IRLevel::MachineSSA, graph->ir_level());
        ASSERT_EQ(2u, entry->instructions().size());
        auto owner =
            entry->instruction_at(0).as<AddSMIWithSideExitInstruction>();
        check_side_exit_accessors(owner);
        EXPECT_TRUE(add.is_poisoned());
        EXPECT_TRUE(snapshot.is_poisoned());
        EXPECT_EQ(lhs.id(), owner.lhs().instruction_id());
        EXPECT_EQ(rhs.id(), owner.rhs().instruction_id());
        ASSERT_EQ(1u, owner.side_exit_arguments().size());
        EXPECT_EQ(lhs.id(), owner.side_exit_arguments()[0].instruction_id());

        BareReturnInstruction rewritten_return =
            entry->instruction_at(1).as<BareReturnInstruction>();
        EXPECT_TRUE(return_instruction.is_poisoned());
        EXPECT_EQ(owner.id(), rewritten_return.return_value().instruction_id());

        const SideExitRegion &region =
            session.storage()->side_exit_region(owner.side_exit_region());
        ASSERT_EQ(1u, region.parameter_ids().size());
        ASSERT_EQ(1u, region.instruction_ids().size());
        EXPECT_NE(snapshot.id(), region.instruction_ids()[0]);
        EXPECT_EQ(InstructionKind::ExitToInterpreter,
                  region.instruction_at(0).kind());
    }

    TEST(JitSideExitLowering, PreservesBinaryArithmeticSubkinds)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array core_subkinds = {
            BinaryArithmeticSMIWithSnapshotSubkind::AddSMI,
            BinaryArithmeticSMIWithSnapshotSubkind::SubSMI,
            BinaryArithmeticSMIWithSnapshotSubkind::MulSMI,
            BinaryArithmeticSMIWithSnapshotSubkind::RShiftSMI,
            BinaryArithmeticSMIWithSnapshotSubkind::LShiftSMI,
            BinaryArithmeticSMIWithSnapshotSubkind::FloorDivSMI,
            BinaryArithmeticSMIWithSnapshotSubkind::ModSMI};
        std::array machine_ssa_subkinds = {
            BinaryArithmeticSMIWithSideExitSubkind::AddSMIWithSideExit,
            BinaryArithmeticSMIWithSideExitSubkind::SubSMIWithSideExit,
            BinaryArithmeticSMIWithSideExitSubkind::MulSMIWithSideExit,
            BinaryArithmeticSMIWithSideExitSubkind::RShiftSMIWithSideExit,
            BinaryArithmeticSMIWithSideExitSubkind::LShiftSMIWithSideExit,
            BinaryArithmeticSMIWithSideExitSubkind::FloorDivSMIWithSideExit,
            BinaryArithmeticSMIWithSideExitSubkind::ModSMIWithSideExit};
        std::array<ProgramValueRef, 1> captured = {ProgramValueRef(lhs)};
        Instruction result = lhs;
        for(size_t index = 0; index < core_subkinds.size(); ++index)
        {
            SnapshotInstruction snapshot =
                builder.emplace_instruction<SnapshotInstruction>(
                    entry, captured,
                    BytecodePCOffset{static_cast<uint32_t>(10 + index)});
            result = builder.emplace_instruction<
                BinaryArithmeticSMIWithSnapshotInstruction>(
                entry, core_subkinds[index], TaggedValueRef(lhs),
                TaggedValueRef(rhs), SnapshotRef(snapshot));
        }
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(result));
        ControlFlowGraph *graph = builder.finalize();

        auto lowered = lower_to_machine_ssa(session, *graph);

        ASSERT_TRUE(lowered);
        static_assert(core_subkinds.size() == machine_ssa_subkinds.size());
        ASSERT_EQ(core_subkinds.size() + 1, entry->instructions().size());
        for(size_t index = 0; index < machine_ssa_subkinds.size(); ++index)
        {
            EXPECT_EQ(machine_ssa_subkinds[index],
                      entry->instruction_at(index)
                          .as<BinaryArithmeticSMIWithSideExitInstruction>()
                          .subkind());
        }
    }

    TEST(JitSideExitLowering, RegionResumeCapturesReplacementAddSMIResult)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> add_captured = {ProgramValueRef(lhs)};
        SnapshotInstruction add_snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, add_captured, BytecodePCOffset{11});
        AddSMIInstruction add = builder.emplace_instruction<AddSMIInstruction>(
            entry, TaggedValueRef(lhs), TaggedValueRef(rhs),
            SnapshotRef(add_snapshot));
        std::array<ProgramValueRef, 1> resume_captured = {ProgramValueRef(add)};
        SnapshotInstruction resume_snapshot =
            builder.emplace_instruction<SnapshotInstruction>(
                entry, resume_captured, BytecodePCOffset{13});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(resume_snapshot));
        ControlFlowGraph *graph = builder.finalize();

        auto lowered = lower_to_machine_ssa(session, *graph);

        ASSERT_TRUE(lowered);
        ASSERT_EQ(2u, entry->instructions().size());
        auto lowered_add =
            entry->instruction_at(0).as<AddSMIWithSideExitInstruction>();
        auto resume = entry->instruction_at(1)
                          .as<ResumeInInterpreterWithSideExitInstruction>();
        EXPECT_TRUE(add.is_poisoned());
        ASSERT_EQ(1u, resume.side_exit_arguments().size());
        EXPECT_EQ(lowered_add.id(),
                  resume.side_exit_arguments()[0].instruction_id());

        const SideExitRegion &region =
            session.storage()->side_exit_region(resume.side_exit_region());
        ASSERT_EQ(1u, region.parameter_ids().size());
        ASSERT_EQ(1u, region.instruction_ids().size());
        ExitToInterpreterInstruction exit =
            region.instruction_at(0).as<ExitToInterpreterInstruction>();
        ASSERT_EQ(1u, exit.captured_values().size());
        EXPECT_EQ(region.parameter_ids()[0],
                  exit.captured_values()[0].instruction_id());
    }

    TEST(JitSideExitLowering, SinksNotPresentWithoutBindingAnInput)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        auto empty = builder.emplace_instruction<NotPresentInstruction>(entry);
        std::array captured = {ProgramValueRef(empty)};
        auto snapshot = builder.emplace_instruction<SnapshotInstruction>(
            entry, captured, BytecodePCOffset{17});
        builder.emplace_instruction<ResumeInInterpreterInstruction>(
            entry, SnapshotRef(snapshot));
        ControlFlowGraph *graph = builder.finalize();
        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_EQ(1u, entry->instructions().size());
        auto owner = entry->instruction_at(0)
                         .as<ResumeInInterpreterWithSideExitInstruction>();
        EXPECT_EQ(0u, owner.side_exit_arguments().size());
    }
}  // namespace cl::jit
