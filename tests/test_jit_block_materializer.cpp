#include "jit/block_materializer.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <map>
#include <span>
#include <variant>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using Edge = AllocatedEdge<int>;
        using Arm = LoweredArm<int>;

        struct Input
        {
            TransferSequence entry_phases;
            std::vector<InstructionId> body_ids;
            InstructionId terminator_id;
            std::map<InstructionId, TransferSequence> before_phases;
            TransferSequence exit_phases;
            std::vector<Edge> arms;

            mutable size_t entry_queries = 0;
            mutable size_t exit_queries = 0;
            mutable size_t edge_queries = 0;
            mutable std::vector<InstructionId> before_queries{};

            TransferSequence entry() const
            {
                ++entry_queries;
                return entry_phases;
            }

            std::span<const InstructionId> body() const { return body_ids; }
            InstructionId terminator() const { return terminator_id; }

            TransferSequence before(InstructionId id) const
            {
                before_queries.push_back(id);
                auto it = before_phases.find(id);
                return it == before_phases.end() ? TransferSequence{}
                                                 : it->second;
            }

            TransferSequence exit() const
            {
                ++exit_queries;
                return exit_phases;
            }

            std::span<const Edge> edges() const
            {
                ++edge_queries;
                return arms;
            }
        };

        enum class Kind
        {
            Original,
            Terminal,
            Unconditional,
            Conditional
        };

        struct Output
        {
            std::vector<InstructionId> ids;
            std::vector<Kind> kinds;
            std::vector<Copies> before;
            std::vector<Arm> arms;

            void record(Kind kind, InstructionId id, const Copies &copies)
            {
                ids.push_back(id);
                kinds.push_back(kind);
                before.push_back(copies);
            }

            void emit_original(InstructionId id, const Copies &copies)
            {
                record(Kind::Original, id, copies);
            }

            void emit_terminal(InstructionId id, const Copies &copies)
            {
                record(Kind::Terminal, id, copies);
            }

            void emit_unconditional_branch(InstructionId id,
                                           const Copies &copies, const Arm &arm)
            {
                record(Kind::Unconditional, id, copies);
                arms.push_back(arm);
            }

            void emit_conditional_branch(InstructionId id, const Copies &copies,
                                         const Arm &taken, const Arm &other)
            {
                record(Kind::Conditional, id, copies);
                arms.push_back(taken);
                arms.push_back(other);
            }
        };

        Output lower(const Input &input, Kind terminator)
        {
            Output out;
            materialize_block(input, out);
            auto expected_ids = input.body_ids;
            expected_ids.push_back(input.terminator_id);
            EXPECT_EQ(1u, input.entry_queries);
            EXPECT_EQ(expected_ids, input.before_queries);
            EXPECT_EQ(1u, input.edge_queries);
            EXPECT_EQ(input.arms.empty() ? 0u : 1u, input.exit_queries);
            EXPECT_EQ(expected_ids, out.ids);
            std::vector<Kind> expected_kinds(input.body_ids.size(),
                                             Kind::Original);
            expected_kinds.push_back(terminator);
            EXPECT_EQ(expected_kinds, out.kinds);
            EXPECT_EQ(input.arms.size(), out.arms.size());
            for(size_t i = 0; i < input.arms.size(); ++i)
            {
                EXPECT_EQ(input.arms[i].original_target,
                          out.arms.at(i).original_target);
            }
            return out;
        }

        constexpr InstructionId i7(7), i8(8), i9(9), i10(10);
        constexpr auto gpr = RegisterClass::GPR;
        constexpr PhysicalRegister x1(gpr, 1), x2(gpr, 2);
        constexpr PhysicalRegister v0(RegisterClass::SIMD, 0);
        constexpr StackLocation slot0(StackLocationKind::SpillSlot, -1);
        constexpr StackLocation slot1(StackLocationKind::SpillSlot, -2);
        constexpr StackLocation slot2(StackLocationKind::SpillSlot, -3);

        const std::array reload{Transfer{gpr, PhysicalLocation::stack(slot0),
                                         PhysicalLocation::reg(x1)}};
        const std::array move{Transfer{gpr, PhysicalLocation::reg(x1),
                                       PhysicalLocation::reg(x2)}};
        const std::array store{Transfer{gpr, PhysicalLocation::reg(x2),
                                        PhysicalLocation::stack(slot1)}};
        const std::array fp_reload{Transfer{RegisterClass::SIMD,
                                            PhysicalLocation::stack(slot2),
                                            PhysicalLocation::reg(v0)}};
        const std::array swap_phase{move[0],
                                    Transfer{gpr, PhysicalLocation::reg(x2),
                                             PhysicalLocation::reg(x1)}};

        void expect_load(const InsertedCopy &copy, PhysicalRegister reg,
                         StackLocation slot)
        {
            const auto *load = std::get_if<LoadStack>(&copy);
            ASSERT_NE(nullptr, load);
            EXPECT_EQ(AnyRegister(reg), load->destination);
            EXPECT_EQ(slot.kind(), load->source.kind());
            EXPECT_EQ(slot.frame_offset(), load->source.frame_offset());
        }

        void expect_store(const InsertedCopy &copy, PhysicalRegister reg)
        {
            const auto *op = std::get_if<StoreStack>(&copy);
            ASSERT_NE(nullptr, op);
            EXPECT_EQ(AnyRegister(reg), op->source);
            EXPECT_EQ(slot1.kind(), op->destination.kind());
            EXPECT_EQ(slot1.frame_offset(), op->destination.frame_offset());
        }

        void expect_reload_and_move(const Copies &copies)
        {
            expect_load(copies.gpr.at(0), x1, slot0);
            const auto *op = std::get_if<Mov>(&copies.gpr.at(1));
            ASSERT_NE(nullptr, op);
            EXPECT_EQ(AnyRegister(x2), op->destination);
            EXPECT_EQ(AnyRegister(x1), op->source);
        }
    }  // namespace

    TEST(JitBlockMaterializer, TerminalOnlyCombinesEntryAndBefore)
    {
        auto out =
            lower({{reload, reload}, {}, i7, {{i7, {move, store}}}, {}, {}},
                  Kind::Terminal);
        const auto &copies = out.before.at(0);
        EXPECT_TRUE(copies.simd.empty());
        ASSERT_EQ(3u, copies.gpr.size());
        expect_reload_and_move(copies);
        expect_store(copies.gpr[2], x1);
    }

    TEST(JitBlockMaterializer, EqualTargetsReceiveIndependentExitAndEdgeCopies)
    {
        auto out = lower({{reload},
                          {i7, i8},
                          i9,
                          {{i7, {move}}, {i8, {store}}},
                          {reload, move},
                          {{3, {store, reload}}, {3, {}}}},
                         Kind::Conditional);
        const auto &first = out.before.at(0);
        EXPECT_TRUE(first.simd.empty());
        ASSERT_EQ(2u, first.gpr.size());
        expect_reload_and_move(first);
        const auto &second = out.before.at(1);
        EXPECT_TRUE(second.simd.empty());
        ASSERT_EQ(1u, second.gpr.size());
        expect_store(second.gpr[0], x2);
        EXPECT_TRUE(out.before.at(2).empty());

        const auto &taken = out.arms.at(0);
        const auto &other = out.arms.at(1);
        EXPECT_TRUE(taken.needs_helper());
        EXPECT_TRUE(other.needs_helper());
        EXPECT_TRUE(taken.copies.simd.empty());
        EXPECT_TRUE(other.copies.simd.empty());
        ASSERT_EQ(3u, taken.copies.gpr.size());
        ASSERT_EQ(2u, other.copies.gpr.size());
        expect_reload_and_move(taken.copies);
        expect_store(taken.copies.gpr[2], x1);
        expect_reload_and_move(other.copies);
    }

    TEST(JitBlockMaterializer,
         UnconditionalBranchSeparatesBeforeFromBothEdgeClasses)
    {
        auto out = lower({{reload, reload},
                          {},
                          i10,
                          {{i10, {move, store}}},
                          {reload},
                          {{4, {move, fp_reload}}}},
                         Kind::Unconditional);
        const auto &before = out.before.at(0);
        EXPECT_TRUE(before.simd.empty());
        ASSERT_EQ(3u, before.gpr.size());
        expect_reload_and_move(before);
        expect_store(before.gpr[2], x1);

        const auto &arm = out.arms.at(0);
        EXPECT_TRUE(arm.needs_helper());
        ASSERT_EQ(2u, arm.copies.gpr.size());
        expect_reload_and_move(arm.copies);
        ASSERT_EQ(1u, arm.copies.simd.size());
        expect_load(arm.copies.simd[0], v0, slot2);
    }

    TEST(JitBlockMaterializer, RepeatedSwapsCancelOnlyOnTheSelectedArm)
    {
        auto out = lower({{swap_phase, swap_phase},
                          {i9},
                          i7,
                          {{i7, {reload}}},
                          {swap_phase},
                          {{4, {swap_phase}}, {3, {}}}},
                         Kind::Conditional);
        EXPECT_TRUE(out.before.at(0).empty());
        const auto &before = out.before.at(1);
        EXPECT_TRUE(before.simd.empty());
        ASSERT_EQ(1u, before.gpr.size());
        expect_load(before.gpr[0], x1, slot0);
        EXPECT_FALSE(out.arms.at(0).needs_helper());
        EXPECT_TRUE(out.arms.at(1).needs_helper());
        EXPECT_EQ(3u, out.arms.at(1).copies.gpr.size());
    }

    TEST(JitBlockMaterializer, SIMDAloneRequiresAHelper)
    {
        auto out = lower({{}, {}, i7, {}, {}, {{3, {}}, {4, {fp_reload}}}},
                         Kind::Conditional);
        EXPECT_TRUE(out.before.at(0).empty());
        EXPECT_FALSE(out.arms.at(0).needs_helper());
        const auto &arm = out.arms.at(1);
        EXPECT_TRUE(arm.needs_helper());
        EXPECT_TRUE(arm.copies.gpr.empty());
        ASSERT_EQ(1u, arm.copies.simd.size());
        expect_load(arm.copies.simd[0], v0, slot2);
    }
}  // namespace cl::jit
