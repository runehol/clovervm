#include "jit/allocation/overlap.h"

#include <gtest/gtest.h>

namespace cl::jit::allocation
{
    TEST(JitAllocationOverlap, ProbeAcceptsFreeLocationsAndCoverageGaps)
    {
        Bundle bundle{};
        bundle.coverage = {{1, 8}, {14, 26}};
        const SliceCoverage coverage{0, 1, 2, 22};
        const PhysicalLocation reg =
            PhysicalLocation::reg({RegisterClass::GPR, 0});
        const PhysicalLocation spill =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -8});
        OccupancyTable occupancy;
        occupancy.get_or_create(reg) = {{{0, 2}, SliceId(0)},
                                        {{8, 14}, SliceId(1)},
                                        {{22, 26}, SliceId(2)}};
        const auto gap =
            std::get<FreePlacement>(probe(bundle, coverage, occupancy, reg));
        EXPECT_TRUE(gap.location.exactly_matches(reg));
        EXPECT_EQ(1u, gap.insertion_index);
        const auto empty =
            std::get<FreePlacement>(probe(bundle, coverage, occupancy, spill));
        EXPECT_TRUE(empty.location.exactly_matches(spill));
        EXPECT_EQ(0u, empty.insertion_index);
    }

    TEST(JitAllocationOverlap, ProbeSavesCandidateAndResumesAfterFirstConflict)
    {
        Bundle bundle{};
        bundle.coverage = {{1, 8}, {14, 26}};
        const SliceCoverage coverage{0, 1, 2, 22};
        const PhysicalLocation reg =
            PhysicalLocation::reg({RegisterClass::GPR, 1});
        const PhysicalLocation stack =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 16});
        OccupancyTable occupancy;
        occupancy.get_or_create(reg) = {{{0, 16}, SliceId(3)},
                                        {{18, 24}, SliceId(4)}};
        occupancy.get_or_create(stack) = {{{10, 30}, SliceId(5)}};

        auto saved =
            std::get<ConflictProbe>(probe(bundle, coverage, occupancy, reg));
        auto other =
            std::get<ConflictProbe>(probe(bundle, coverage, occupancy, stack));

        EXPECT_TRUE(other.location.exactly_matches(stack));
        EXPECT_EQ((OccupiedInterval{{14, 22}, SliceId(5)}), other.current);
        EXPECT_FALSE(other.remaining.next());

        EXPECT_TRUE(saved.location.exactly_matches(reg));
        EXPECT_EQ((OccupiedInterval{{2, 8}, SliceId(3)}), saved.current);
        auto eviction = saved.remaining;
        EXPECT_EQ((OccupiedInterval{{14, 16}, SliceId(3)}), eviction.next());
        EXPECT_EQ((OccupiedInterval{{18, 22}, SliceId(4)}), eviction.next());
        EXPECT_FALSE(eviction.next());
        EXPECT_EQ((OccupiedInterval{{14, 16}, SliceId(3)}),
                  saved.remaining.next());
    }

    TEST(JitAllocationOverlap, CopiesResumeAcrossGapsAndClipBothEnds)
    {
        Bundle bundle{};
        bundle.coverage = {{1, 8}, {14, 26}};
        const SliceCoverage coverage{0, 1, 2, 22};
        const SliceId a(0), b(1), c(2);
        const Occupancy occupied{{{0, 6}, a}, {{7, 16}, b}, {{18, 24}, c}};
        OverlapIterator probe(bundle, coverage, occupied);
        EXPECT_EQ((OccupiedInterval{{2, 6}, a}), probe.next());

        OverlapIterator copy = probe;
        EXPECT_EQ((OccupiedInterval{{7, 8}, b}), copy.next());
        EXPECT_EQ((OccupiedInterval{{14, 16}, b}), copy.next());
        EXPECT_EQ((OccupiedInterval{{18, 22}, c}), copy.next());
        EXPECT_FALSE(copy.next());

        EXPECT_EQ((OccupiedInterval{{7, 8}, b}), probe.next());
        EXPECT_EQ((OccupiedInterval{{14, 16}, b}), probe.next());
        EXPECT_EQ((OccupiedInterval{{18, 22}, c}), probe.next());
        EXPECT_FALSE(probe.next());
        EXPECT_FALSE(probe.next());
    }

    TEST(JitAllocationOverlap, SkipsOccupantsBeforeSliceAndInsideGap)
    {
        Bundle bundle{};
        bundle.coverage = {{0, 100}, {2000, 2010}};
        const SliceCoverage coverage{0, 1, 98, 2006};
        Occupancy occupied;
        for(Position p = 0; p < 2004; p += 2)
            occupied.push_back({{p, p + 2}, SliceId(0)});
        OverlapIterator probe(bundle, coverage, occupied);
        EXPECT_EQ((OccupiedInterval{{98, 100}, SliceId(0)}), probe.next());
        EXPECT_EQ((OccupiedInterval{{2000, 2002}, SliceId(0)}), probe.next());
        EXPECT_EQ((OccupiedInterval{{2002, 2004}, SliceId(0)}), probe.next());
        EXPECT_FALSE(probe.next());
    }

    TEST(JitAllocationOverlap, TouchingAndEmptyOccupancyAreFree)
    {
        Bundle bundle{};
        bundle.coverage = {{2, 4}, {8, 10}, {12, 16}};
        const SliceCoverage coverage{0, 2, 2, 14};
        const Occupancy occupied{
            {{0, 2}, SliceId(0)}, {{4, 8}, SliceId(1)}, {{14, 16}, SliceId(2)}};
        OverlapIterator probe(bundle, coverage, occupied);
        EXPECT_FALSE(probe.next());
        EXPECT_FALSE(probe.next());
        const Occupancy empty;
        EXPECT_FALSE(OverlapIterator(bundle, coverage, empty).next());
    }

    TEST(JitAllocationOverlap, AdvancesBothCursorsAtEqualEnds)
    {
        Bundle bundle{};
        bundle.coverage = {{1, 4}, {4, 8}, {8, 10}};
        const SliceCoverage coverage{1, 2, 6, 10};
        const Occupancy occupied{{{4, 8}, SliceId(0)}, {{8, 10}, SliceId(1)}};
        OverlapIterator probe(bundle, coverage, occupied);
        EXPECT_EQ((OccupiedInterval{{6, 8}, SliceId(0)}), probe.next());
        EXPECT_EQ((OccupiedInterval{{8, 10}, SliceId(1)}), probe.next());
        EXPECT_FALSE(probe.next());
    }
}  // namespace cl::jit::allocation
