#include "jit/regalloc/assignment.h"

#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

namespace cl::jit::regalloc
{
    namespace
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        using enum AllocationType;
        using enum AssignmentStatus;
        constexpr Frequency uniform[] = {{0, 1}};
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);

        LiveRange definition(uint32_t id, Position position,
                             LocationRequirement requirement)
        {
            return {
                GPR64Raw,
                {{position, Def, A::result(InstructionId(id)), requirement}}};
        }
    }  // namespace

    TEST(JitAssignment, EmptyProblemCompletes)
    {
        const PackedProblem problem{};
        auto state = initial_allocation_state(test::target, problem, 0);
        EXPECT_EQ(Complete, assign(test::target, problem, uniform, state));
        EXPECT_TRUE(state.pending.empty());
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, RotatesOncePerDecisionIncludingFixedPlacements)
    {
        const LiveRangeScan scan{
            {definition(0, 1, LocationRequirement::fixed(x0)),
             definition(1, 3, LocationRequirement::any_register()),
             definition(2, 5, LocationRequirement::any_register())},
            {}};
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Complete, assign(test::target, problem, uniform, state));
        EXPECT_TRUE(state.pending.empty());
        EXPECT_EQ(x0, state.slice_assignment(SliceId(0)));
        EXPECT_EQ(x1, state.slice_assignment(SliceId(1)));
        EXPECT_EQ(x0, state.slice_assignment(SliceId(2)));
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, RepeatedConstraintSplits)
    {
        const LiveRangeScan scan{{{GPR64Raw,
                                   {{1, Def, A::result(InstructionId(0)),
                                     LocationRequirement::fixed(x0)},
                                    {4, Use, A::operand(InstructionId(1), 0),
                                     LocationRequirement::fixed(x1)},
                                    {8, Use, A::operand(InstructionId(2), 0),
                                     LocationRequirement::fixed(x0)}}}},
                                 {}};
        ASSERT_TRUE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Complete, assign(test::target, problem, uniform, state));
        const auto &ids = state.partition(BundleId(0)).slices;
        ASSERT_EQ(3u, ids.size());
        EXPECT_EQ(x0, state.slice_assignment(ids[0]));
        EXPECT_EQ(x1, state.slice_assignment(ids[1]));
        EXPECT_EQ(x0, state.slice_assignment(ids[2]));
        EXPECT_TRUE(state.pending.empty());
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, EvictsRequeuesAndSpillsContinuation)
    {
        // The long slice takes the only SIMD register first. The minimal
        // definition evicts it, forcing the continuation through memory.
        const LiveRangeScan scan{{{SIMD64,
                                   {{1, Def, A::result(InstructionId(0)),
                                     LocationRequirement::any_register()},
                                    {8, Use, A::operand(InstructionId(2), 0),
                                     LocationRequirement::any_register()}}},
                                  {SIMD64,
                                   {{3, Def, A::result(InstructionId(1)),
                                     LocationRequirement::any_register()}}}},
                                 {}};
        ASSERT_TRUE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Complete, assign(test::target, problem, uniform, state));
        ASSERT_TRUE(state.pending.empty());
        EXPECT_GT(state.conflict_marks.generation, 0u);
        const auto reg = PhysicalLocation::reg(test::simds[0]);
        EXPECT_EQ(reg, state.slice_assignment(SliceId(1)));
        const auto &ids = state.partition(BundleId(0)).slices;
        ASSERT_EQ(3u, ids.size());
        ASSERT_EQ(1u, state.spill_region.count(SIMD64));
        EXPECT_EQ(reg, state.slice_assignment(ids.front()));
        EXPECT_EQ(state.spill_region.slot(SIMD64, 0),
                  state.slice_assignment(ids[1]));
        EXPECT_EQ(reg, state.slice_assignment(ids.back()));
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, FixedCellCanEvictRegardlessOfStackKind)
    {
        for(auto kind:
            {StackLocationKind::LocalOrTemporary, StackLocationKind::SpillSlot})
        {
            SCOPED_TRACE(testing::PrintToString(kind));
            const auto cell = PhysicalLocation::stack({kind, -8});
            // The longer range takes the cell before the shorter range
            // splits and exposes its mandatory use at position 6.
            const LiveRangeScan scan{
                {{GPR64Raw,
                  {{1, Def, A::result(InstructionId(1)),
                    LocationRequirement::fixed(cell)},
                   {12, Use, A::operand(InstructionId(6), 0),
                    LocationRequirement::any_location()}}},
                 {GPR64Raw,
                  {{3, Def, A::result(InstructionId(2)),
                    LocationRequirement::fixed(x0)},
                   {6, Use, A::operand(InstructionId(3), 0),
                    LocationRequirement::fixed(cell)}}}},
                {}};
            ASSERT_TRUE(well_formed(test::target, scan));
            ASSERT_TRUE(feasible(test::target, scan));
            const auto problem =
                finalize(test::target, scan, pack(scan), uniform);
            auto state = initial_allocation_state(test::target, problem, -8);
            ASSERT_EQ(Complete, assign(test::target, problem, uniform, state));
            test::check_assignment(test::target, problem, state);
        }
    }

    TEST(JitAssignment, InfeasibleFixedConflictIsBlocked)
    {
        const LiveRangeScan scan{
            {definition(0, 1, LocationRequirement::fixed(x0)),
             definition(1, 1, LocationRequirement::fixed(x0))},
            {}};
        ASSERT_TRUE(well_formed(test::target, scan));
        ASSERT_FALSE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Blocked, assign(test::target, problem, uniform, state));
        ASSERT_EQ(1u, state.pending.size());
        EXPECT_EQ(SliceId(1), state.pending.top());
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, FrameOverflowLeavesFailedSlicePending)
    {
        const LiveRangeScan scan{
            {definition(0, 1, LocationRequirement::fixed(x0)),
             definition(1, 1, LocationRequirement::fixed(x1)),
             definition(2, 1, LocationRequirement::any_location())},
            {}};
        ASSERT_TRUE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, INT32_MIN);
        ASSERT_EQ(FrameOverflow, assign(test::target, problem, uniform, state));
        ASSERT_EQ(1u, state.pending.size());
        EXPECT_EQ(SliceId(2), state.pending.top());
        EXPECT_EQ(INT32_MIN, state.spill_region.boundary());
        EXPECT_EQ(0u, state.spill_region.count(GPR64Raw));
        test::check_assignment(test::target, problem, state);
    }
    namespace
    {
        // Give each register one full demand or two disjoint half demands,
        // then relax individual requirements. The witness is local to this
        // position. Values can remain live across arbitrarily many demands.
        struct ProblemGenerator
        {
            std::mt19937 rng;
            LiveRangeScan scan;
            std::vector<Frequency> frequencies;
            std::vector<LiveRangeId> gprs, simds;
            uint32_t next_id = 0;

            explicit ProblemGenerator(uint32_t seed) : rng(seed) {}

            static constexpr std::array registers{test::gprs[0], test::gprs[1],
                                                  test::simds[0]};

            std::vector<LiveRangeId> &values(PhysicalRegister reg)
            {
                return reg.register_class() == RegisterClass::GPR ? gprs
                                                                  : simds;
            }

            LocationRequirement requirement(PhysicalRegister reg)
            {
                switch(rng() % 3)
                {
                    case 0:
                        return LocationRequirement::fixed(
                            PhysicalLocation::reg(reg));
                    case 1:
                        return LocationRequirement::any_register();
                    default:
                        return LocationRequirement::any_location(
                            rng() % 2 ? RegisterPreference::PreferRegister
                                      : RegisterPreference::None);
                }
            }

            LiveRangeOccurrence define(PhysicalRegister reg, Position p,
                                       A anchor, LocationRequirement req)
            {
                const LiveRangeId id(
                    static_cast<uint32_t>(scan.live_ranges.size()));
                const auto type = reg.register_class() == RegisterClass::GPR
                                      ? GPR64Raw
                                      : SIMD64;
                scan.live_ranges.push_back({type, {{p, Def, anchor, req}}});
                if(anchor.kind() == A::Kind::Result)
                    values(reg).push_back(id);
                return {id, 0};
            }

            LiveRangeOccurrence use(PhysicalRegister reg, Position p, A anchor)
            {
                const auto &available = values(reg);
                const LiveRangeId id = available[rng() % available.size()];
                auto &occurrences = scan.live_ranges[id.value()].occurrences;
                const auto index =
                    static_cast<OccurrenceIndex>(occurrences.size());
                occurrences.push_back({p, Use, anchor, requirement(reg)});
                return {id, index};
            }

            void instruction(Position p)
            {
                const InstructionId id(next_id++);
                const auto result = registers[rng() % registers.size()];
                const bool reuse = rng() % 3 == 0;
                const Position def = reuse || rng() % 2 ? late(p) : p;
                size_t operand = 0;
                std::optional<LiveRangeOccurrence> input;
                if(def != p)
                    input = use(result, p, A::operand(id, operand++));
                // Keep all Early uses before Late uses, even when we draw
                // the same value twice. Other inputs to a reuse are Late.
                const Position read = reuse || rng() % 2 ? late(p) : p;
                for(size_t i = 0; i < registers.size(); ++i)
                {
                    const auto reg = registers[i];
                    if(reg == result)
                        continue;
                    switch(rng() % 5)
                    {
                        case 0:
                            define(reg, p, A::temporary(id, i),
                                   LocationRequirement::any_register());
                            break;
                        case 1:
                            define(reg, late(p), A::clobber(id, i),
                                   LocationRequirement::fixed(
                                       PhysicalLocation::reg(reg)));
                            break;
                        default:
                            use(reg, read, A::operand(id, operand++));
                    }
                }
                const auto output =
                    define(result, def, A::result(id), requirement(result));
                if(reuse)
                    scan.connections.push_back(
                        {*input, output, frequencies.back().frequency});
            }

            void generate()
            {
                Position p = 0;
                for(uint32_t block = 0; block < 3; ++block)
                {
                    const uint64_t frequency =
                        block == 1 ? (rng() % 2 ? 10 : 100) : 1;
                    std::vector<LiveRangeOccurrence> arguments;
                    if(block)
                    {
                        for(auto reg: registers)
                            arguments.push_back(
                                use(reg, p,
                                    A::edge_argument(BlockEdgeId(block),
                                                     arguments.size())));
                        p = next(p);
                    }
                    gprs.clear();
                    simds.clear();
                    for(size_t i = 0; i < registers.size(); ++i)
                    {
                        const auto reg = registers[i];
                        const auto param = define(
                            reg, late(p), A::result(InstructionId(next_id++)),
                            requirement(reg));
                        if(block)
                            scan.connections.push_back(
                                {arguments[i], param,
                                 std::min(frequency,
                                          frequencies.back().frequency)});
                    }
                    frequencies.push_back({p, frequency});
                    p = next(p);
                    const size_t count = 3 + rng() % 6;
                    for(size_t i = 0; i < count; ++i, p = next(p))
                        instruction(p);
                }
            }
        };
    }  // namespace

    TEST(JitAssignment, CompletesGeneratedFeasibleProblems)
    {
        for(uint32_t seed = 0; seed < 64; ++seed)
        {
            SCOPED_TRACE(seed);
            ProblemGenerator generator(seed);
            generator.generate();
            auto &scan = generator.scan;
            const auto &frequencies = generator.frequencies;
            ASSERT_TRUE(well_formed(test::target, scan));
            ASSERT_TRUE(feasible(test::target, scan));
            order_connections_for_packing(scan);
            const auto problem =
                finalize(test::target, scan, pack(scan), frequencies);
            auto state = initial_allocation_state(test::target, problem, 0);
            ASSERT_EQ(Complete,
                      assign(test::target, problem, frequencies, state));
            ASSERT_TRUE(state.pending.empty());
            ASSERT_NO_FATAL_FAILURE(
                test::check_assignment(test::target, problem, state));
            test::publish_and_check(problem, state);
        }
    }
}  // namespace cl::jit::regalloc
