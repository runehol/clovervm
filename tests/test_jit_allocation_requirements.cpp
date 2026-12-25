#include "jit/allocation/packing.h"
#include "jit/allocation/requirements.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <array>
#include <vector>

namespace cl::jit::allocation
{
    namespace
    {
        FixedLocation reg(uint8_t n)
        {
            return {PhysicalLocation::reg({test::gpr, n})};
        }

        LiveRange make_range(OccurrenceIndex count)
        {
            LiveRange range{AllocationType::GPR64, {}};
            range.occurrences.push_back(
                {1, OccurrenceKind::Def,
                 OccurrenceAnchor::result(InstructionId(0)), AnyLocation{},
                 false});
            for(OccurrenceIndex i = 1; i < count; ++i)
                range.occurrences.push_back(
                    {2, OccurrenceKind::Use,
                     OccurrenceAnchor::operand(InstructionId(1), i - 1),
                     AnyLocation{}, false});
            return range;
        }
    }  // namespace

    TEST(JitAllocationPacking, NextChangeSkipsCompatibleRequirements)
    {
        constexpr Frequency uniform[] = {{0, 1}};
        LiveRangeScan scan{{make_range(5)}, {}};
        auto &os = scan.live_ranges.front().occurrences;
        os[0].requirement = reg(0);
        os[2].requirement = AnyRegister{};
        os[3].requirement = reg(0);
        os[4].requirement = reg(1);
        const PackedProblem packed =
            finalize(test::target, scan, pack(scan), uniform);
        EXPECT_EQ((std::vector<OccurrenceIndex>{4, 2, 3, 4, 5}),
                  packed.bundles.front().next_change);
    }

    TEST(JitAllocationPacking, NextChangeMatchesForwardScan)
    {
        // Model accepted locations independently as bits for x0, x1, the
        // non-pool register x2, two stack cells and an arbitrary spill.
        struct Choice
        {
            LocationRequirement requirement;
            unsigned accepted;
        };
        using enum StackLocationKind;
        const std::array choices{
            Choice{AnyLocation{}, 0b111111},
            Choice{AnyRegister{}, 0b000011},
            Choice{reg(0), 0b000001},
            Choice{reg(1), 0b000010},
            Choice{reg(2), 0b000100},
            Choice{
                FixedLocation{PhysicalLocation::stack({IncomingParameter, 0})},
                0b001000},
            Choice{FixedLocation{
                       PhysicalLocation::stack({OutgoingCallArgument, 0})},
                   0b001000},
            Choice{
                FixedLocation{PhysicalLocation::stack({IncomingParameter, 8})},
                0b010000}};
        constexpr OccurrenceIndex n = 4;
        LiveRange range = make_range(n);
        std::array<unsigned, n> masks;
        // Enumerate every four-occurrence sequence, including repetitions.
        size_t count = 1;
        for(OccurrenceIndex i = 0; i < n; ++i)
            count *= choices.size();
        for(size_t sequence = 0; sequence < count; ++sequence)
        {
            size_t code = sequence;
            for(OccurrenceIndex i = 0; i < n; ++i)
            {
                const Choice &choice = choices[code % choices.size()];
                code /= choices.size();
                range.occurrences[i].requirement = choice.requirement;
                masks[i] = choice.accepted;
            }
            const auto table =
                build_next_change(test::target, range.occurrences);
            ASSERT_EQ(n, table.size());
            for(OccurrenceIndex i = 0; i < n; ++i)
            {
                OccurrenceIndex j = i + 1;
                while(j < n && (masks[i] & masks[j]) == masks[i])
                    ++j;
                ASSERT_EQ(j, table[i])
                    << "sequence " << sequence << ", index " << i;
            }
        }
    }
}  // namespace cl::jit::allocation
