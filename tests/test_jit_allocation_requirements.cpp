#include "jit/regalloc/packing.h"
#include "jit/regalloc/requirements.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <vector>

namespace cl::jit::regalloc
{
    namespace
    {
        LocationRequirement reg(uint8_t n)
        {
            return LocationRequirement::fixed(
                PhysicalLocation::reg({test::gpr, n}));
        }

        LiveRange make_range(OccurrenceIndex count)
        {
            LiveRange range{AllocationType::GPR64Raw, {}};
            range.occurrences.push_back(
                {1, OccurrenceKind::Def,
                 OccurrenceAnchor::result(InstructionId(0)),
                 LocationRequirement::any_location()});
            for(OccurrenceIndex i = 1; i < count; ++i)
                range.occurrences.push_back(
                    {2, OccurrenceKind::Use,
                     OccurrenceAnchor::operand(InstructionId(1), i - 1),
                     LocationRequirement::any_location()});
            return range;
        }
    }  // namespace

#ifndef NDEBUG
    TEST(JitAllocationRequirementDeathTest, ChecksUnionMemberBeforeReading)
    {
        const auto any = LocationRequirement::any_register();
        EXPECT_DEATH((void)any.register_preference(), "AnyLocation");
        EXPECT_DEATH((void)any.fixed_location(), "FixedLocation");
        const auto fixed = reg(0);
        EXPECT_DEATH((void)fixed.register_preference(), "AnyLocation");
        const auto flexible = LocationRequirement::any_location();
        EXPECT_DEATH((void)flexible.fixed_location(), "FixedLocation");
    }
#endif

    TEST(JitAllocationPacking, NextChangeSkipsCompatibleRequirements)
    {
        constexpr Frequency uniform[] = {{0, 1}};
        LiveRangeScan scan{{make_range(5)}, {}};
        auto &os = scan.live_ranges.front().occurrences;
        os[0].requirement = reg(0);
        os[2].requirement = LocationRequirement::any_register();
        os[3].requirement = reg(0);
        os[4].requirement = reg(1);
        const PackedProblem packed =
            finalize(test::target, scan, pack(scan), uniform);
        EXPECT_EQ((std::vector<OccurrenceIndex>{4, 2, 3, 4, 5}),
                  packed.bundles.front().next_change);
    }

    TEST(JitAllocationPacking, NextChangeAndSummaryMatchForwardScan)
    {
        // Model accepted locations independently as bits for x0, x1, the
        // non-pool register x2, three stack cells and an arbitrary spill.
        struct Choice
        {
            LocationRequirement requirement;
            unsigned accepted;
        };
        using enum StackLocationKind;
        const std::array candidates{
            reg(0).fixed_location(),
            reg(1).fixed_location(),
            reg(2).fixed_location(),
            PhysicalLocation::stack({IncomingParameter, 0}),
            PhysicalLocation::stack({IncomingParameter, 8}),
            PhysicalLocation::stack({OutgoingCallArgument, 0}),
            PhysicalLocation::stack({SpillSlot, -8})};
        const std::array choices{
            Choice{LocationRequirement::any_location(), 0b1111111},
            Choice{LocationRequirement::any_location(
                       RegisterPreference::PreferRegister),
                   0b1111111},
            Choice{LocationRequirement::any_register(), 0b000011},
            Choice{reg(0), 0b000001},
            Choice{reg(1), 0b000010},
            Choice{reg(2), 0b000100},
            Choice{LocationRequirement::fixed(
                       PhysicalLocation::stack({IncomingParameter, 0})),
                   0b001000},
            Choice{LocationRequirement::fixed(
                       PhysicalLocation::stack({OutgoingCallArgument, 0})),
                   0b100000},
            Choice{LocationRequirement::fixed(
                       PhysicalLocation::stack({IncomingParameter, 8})),
                   0b010000}};
        constexpr OccurrenceIndex n = 4;
        constexpr Frequency uniform[] = {{0, 1}};
        LiveRangeScan scan{{make_range(n)}, {}};
        const PackingState state = pack(scan);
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
                scan.live_ranges.front().occurrences[i].requirement =
                    choice.requirement;
                masks[i] = choice.accepted;
            }
            const PackedProblem packed =
                finalize(test::target, scan, state, uniform);
            const Bundle &bundle = packed.bundles.front();
            const auto &table = bundle.next_change;
            ASSERT_EQ(n, table.size());
            for(OccurrenceIndex i = 0; i < n; ++i)
            {
                OccurrenceIndex j = i + 1;
                while(j < n && (masks[i] & masks[j]) == masks[i])
                    ++j;
                ASSERT_EQ(j, table[i])
                    << "sequence " << sequence << ", index " << i;
            }

            for(OccurrenceIndex begin = 0; begin <= n; ++begin)
            {
                for(OccurrenceIndex end = begin; end <= n; ++end)
                {
                    SCOPED_TRACE(::testing::Message()
                                 << "sequence " << sequence << ", range ["
                                 << begin << ", " << end << ")");
                    unsigned accepted = 0b1111111;
                    const PhysicalLocation *first_fixed = nullptr;
                    OccurrenceIndex j = begin;
                    for(; j < end; ++j)
                    {
                        accepted &= masks[j];
                        if(!accepted)
                            break;
                        if(!first_fixed)
                            first_fixed = bundle.occurrences[j]
                                              .requirement.fixed_location_if();
                    }
                    const RequirementSummary result =
                        summarize(test::target, bundle,
                                  {begin, end, std::nullopt, std::nullopt});
                    // Without a fixed occurrence, only x0, x1 and the spill
                    // are candidates, even when every occurrence permits
                    // memory.
                    const unsigned eligible =
                        first_fixed ? accepted : accepted & 0b1000011;
                    for(size_t k = 0; k < candidates.size(); ++k)
                        ASSERT_EQ((eligible & (1u << k)) != 0,
                                  accepts(test::target, bundle.type, result,
                                          candidates[k]))
                            << "candidate " << k;
                    if(j < end)
                    {
                        ASSERT_TRUE(
                            std::holds_alternative<Incompatible>(result));
                        ASSERT_EQ(j, std::get<Incompatible>(result).index);
                        continue;
                    }
                    const auto *r = std::get_if<LocationRequirement>(&result);
                    ASSERT_NE(nullptr, r);
                    if(first_fixed)
                    {
                        const auto *fixed = r->fixed_location_if();
                        ASSERT_NE(nullptr, fixed);
                        ASSERT_TRUE(*first_fixed == *fixed);
                    }
                    else if(accepted == 0b000011)
                        ASSERT_TRUE(r->kind() ==
                                    LocationRequirement::Kind::AnyRegister);
                    else
                    {
                        ASSERT_EQ(LocationRequirement::Kind::AnyLocation,
                                  r->kind());
                        EXPECT_EQ(RegisterPreference::None,
                                  r->register_preference());
                    }
                }
            }
        }
    }

    TEST(JitAllocationPacking, FlexibleRequirementsUseOnlyTheTypedRegisterPool)
    {
        const PhysicalLocation x0 = reg(0).fixed_location();
        const PhysicalLocation d0 = PhysicalLocation::reg(test::simds[0]);
        for(const LocationRequirement &req:
            {LocationRequirement::any_location(),
             LocationRequirement::any_register()})
        {
            const RequirementSummary summary = req;
            for(AllocationType type:
                {AllocationType::GPR32Raw, AllocationType::GPR64Raw,
                 AllocationType::GPR64Tagged, AllocationType::SIMD64,
                 AllocationType::SIMD128})
            {
                const RegisterClass cls = register_class(type);
                EXPECT_EQ(cls == test::gpr,
                          accepts(test::target, type, summary, x0));
                EXPECT_EQ(cls == test::simd,
                          accepts(test::target, type, summary, d0));
                const ScratchPair scratch =
                    test::target.register_class(cls).scratch();
                for(PhysicalRegister r: {scratch.saved, scratch.temporary})
                    EXPECT_FALSE(accepts(test::target, type, summary,
                                         PhysicalLocation::reg(r)));
            }
        }
    }
}  // namespace cl::jit::regalloc
