#include "format.h"

#include "../jit_allocation_reference.h"
#include "jit/regalloc/assignment.h"
#include "jit/regalloc/packing.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <limits>
#include <optional>
#include <string>

namespace cl::jit::regalloc::differential
{
    namespace
    {
        using Json = nlohmann::json;

        Json fixture(const std::string &name = "allocation")
        {
            std::ifstream file("proofs/jit/fixtures/" + name + ".json");
            return Json::parse(file);
        }
    }  // namespace

    TEST(JitAllocatorFormat, DecodesSharedProblemAndConnectionOrder)
    {
        const Problem p = parse_problem(fixture().dump());
        ASSERT_TRUE(feasible(p.target, p.scan));
        ASSERT_EQ(4u, p.scan.live_ranges.size());
        ASSERT_EQ(3u, p.scan.connections.size());
        EXPECT_EQ(p.scan.occurrence(p.scan.connections.front().source).anchor,
                  OccurrenceAnchor::edge_argument(BlockEdgeId(7), 0));
        EXPECT_EQ(
            p.scan.occurrence(p.scan.connections.front().destination).anchor,
            OccurrenceAnchor::result(InstructionId(12)));
        EXPECT_EQ(p.scan.occurrence(p.scan.connections.back().source).anchor,
                  OccurrenceAnchor::operand(InstructionId(13), 0));
        EXPECT_EQ(
            p.scan.occurrence(p.scan.connections.back().destination).anchor,
            OccurrenceAnchor::result(InstructionId(13)));
        EXPECT_TRUE(p.scan.live_ranges[1]
                        .occurrences.front()
                        .requirement.benefits_from_register());
        const auto &req =
            p.scan.live_ranges.front().occurrences.front().requirement;
        EXPECT_EQ(-8, req.fixed_location().stack().byte_offset());
        const Problem reversed =
            parse_problem(fixture("allocation-reversed").dump());
        EXPECT_EQ(p.scan.connections[1].source,
                  reversed.scan.connections.front().source);
        const Problem blocked =
            parse_problem(fixture("allocation-blocked").dump());
        EXPECT_FALSE(feasible(blocked.target, blocked.scan));
        EXPECT_THROW(
            parse_problem(fixture("allocation-duplicate-anchor").dump()),
            FormatError);
    }

    TEST(JitAllocatorFormat, ExportsOnlyDistinctReferencedStackExtents)
    {
        Json input = fixture();
        input["target"]["fixed_cells"].push_back(
            {{"kind", "incoming_parameter"},
             {"byte_offset", -16},
             {"size", 8}});
        input["live_ranges"][1]["occurrences"][0]["requirement"] =
            "any_location_prefer_register";
        const Problem p = parse_problem(input.dump());
        ScanResult result{p.scan, p.frequencies, {}};
        auto &occurrences = result.scan.live_ranges.front().occurrences;
        occurrences.front().requirement =
            LocationRequirement::fixed(PhysicalLocation::stack(
                {StackLocationKind::IncomingParameter, -8}));
        occurrences.back().requirement =
            LocationRequirement::fixed(PhysicalLocation::stack(
                {StackLocationKind::OutgoingCallArgument, -8}));
        input["live_ranges"][0]["occurrences"][1]["requirement"] = "xstack1";
        input["target"]["fixed_cells"][1] = {{"kind", "outgoing_call_argument"},
                                             {"byte_offset", -8},
                                             {"size", 8}};
        EXPECT_EQ(input, Json::parse(serialize_problem(p.target, result)));
    }

    TEST(JitAllocatorFormat, EstimatesConnectionsWithoutReorderingFixture)
    {
        Json input = fixture();
        // Both edges leave at 4 and enter at 7. The reused input is at 8.
        input["frequencies"] = {{0, 1}, {4, 100}, {6, 10}, {8, 1000}};
        const Problem p = parse_problem(input.dump());
        ASSERT_EQ(3u, p.scan.connections.size());
        EXPECT_EQ(10u, p.scan.connections[0].frequency);
        EXPECT_EQ(10u, p.scan.connections[1].frequency);
        EXPECT_EQ(1000u, p.scan.connections[2].frequency);
        const Bundle &merged = p.packed.bundle(BundleId(0));
        const auto neighbors = merged.incident(2, 4);
        ASSERT_EQ(3u, neighbors.size());
        EXPECT_EQ(10u, neighbors[0].frequency);
        EXPECT_EQ(10u, neighbors[1].frequency);
        EXPECT_EQ(1000u, neighbors[2].frequency);
        const Problem original = parse_problem(fixture().dump());
        EXPECT_EQ(1u, original.scan.connections.front().frequency);
    }

    namespace
    {
        constexpr const char *feasible_fixtures[] = {
            "allocation",        "allocation-reversed",
            "allocation-fanout", "allocation-actions",
            "allocation-reload", "allocation-spill-reuse"};

        Problem without_actions(const char *name)
        {
            Json input = fixture(name);
            input.erase("actions");
            return parse_problem(input.dump());
        }

        void check_strategy(Problem p,
                            std::optional<RegisterAllocationError> expected)
        {
            ASSERT_TRUE(well_formed(p.target, p.scan));
            ASSERT_EQ(!expected, feasible(p.target, p.scan));
            // The differential decoder packs in fixture order. Let the
            // production strategy choose its own merge order here.
            order_connections_for_packing(p.scan);
            const PackedProblem problem =
                finalize(p.target, p.scan, pack(p.scan), p.frequencies);
            auto state = initial_allocation_state(p.target, problem, 0);
            const auto status =
                run_strategy(p.target, problem, p.frequencies, state);
            ASSERT_EQ(expected.has_value(), status.has_error());
            if(expected)
                EXPECT_EQ(*expected, status.error());
            test::check_assignment(p.target, problem, state);
        }
    }  // namespace

    TEST(JitAllocatorFormat, GeneratedHistoriesOnSharedProblems)
    {
        for(const char *name: feasible_fixtures)
        {
            SCOPED_TRACE(name);
            const Problem p = without_actions(name);
            ASSERT_TRUE(feasible(p.target, p.scan));
            ASSERT_NO_FATAL_FAILURE(
                test::check_histories(p.target, p.packed, 0));
        }
    }

    TEST(JitAllocatorFormat, StrategyCompletesSharedProblems)
    {
        for(const char *name: feasible_fixtures)
        {
            SCOPED_TRACE(name);
            check_strategy(without_actions(name), std::nullopt);
        }
    }

    TEST(JitAllocatorFormat, StrategyReportsBlockedProblem)
    {
        check_strategy(
            without_actions("allocation-blocked"),
            RegisterAllocationError::UnsatisfiableRegisterConstraints);
    }

    TEST(JitAllocatorFormat, BoundsOwnersSeparatelyFromIndices)
    {
        Json j = fixture();
        auto &ranges = j["live_ranges"];
        auto &result = ranges[0]["occurrences"][0]["anchor"];
        auto &edge = ranges[0]["occurrences"][1]["anchor"];
        auto &source_anchor = j["connections"][0][1];
        constexpr uint64_t max_id = std::numeric_limits<uint32_t>::max();
        constexpr uint64_t max_index = std::numeric_limits<uint64_t>::max();
        result[1] = max_id;
        edge[1] = max_id;
        edge[2] = max_index;
        source_anchor = edge;
        const Problem p = parse_problem(j.dump());
        EXPECT_EQ(
            p.scan.occurrence(p.scan.connections.front().source).anchor,
            OccurrenceAnchor::edge_argument(BlockEdgeId(max_id), max_index));
        EXPECT_EQ(1u, p.scan.connections.front().source.index);
        result[1] = max_id + 1;
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
        result[1] = max_id;
        edge[1] = max_id + 1;
        source_anchor = edge;
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
    }

    TEST(JitAllocatorFormat, ChecksPoolBeforeConstructingTarget)
    {
        Json j = fixture();
        auto &pool = j["target"]["gpr"];
        for(const Json &bad:
            {Json{0, 0}, Json{16}, Json{17}, Json{64}, Json{-1}})
        {
            pool["allocatable"] = bad;
            EXPECT_THROW(parse_problem(j.dump()), FormatError);
        }
        pool["allocatable"] = Json::array();
        pool["temporary"] = 16;
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
    }

    TEST(JitAllocatorFormat, ChecksCellSizeAndSignedDisplacement)
    {
        Json j = fixture();
        auto &cell = j["target"]["fixed_cells"][0];
        for(int32_t offset: {std::numeric_limits<int32_t>::min(),
                             std::numeric_limits<int32_t>::max()})
        {
            cell["byte_offset"] = offset;
            const Problem p = parse_problem(j.dump());
            EXPECT_EQ(offset, p.fixed_cells.front().location.byte_offset());
        }
        for(const Json &bad: {Json(-2147483649LL), Json(2147483648ULL),
                              Json(std::numeric_limits<uint64_t>::max())})
        {
            cell["byte_offset"] = bad;
            EXPECT_THROW(parse_problem(j.dump()), FormatError);
        }
        cell["byte_offset"] = 0;
        cell["size"] = 4;
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
        j["live_ranges"][0]["occurrences"][0]["requirement"] = "any_location";
        EXPECT_NO_THROW(parse_problem(j.dump()));
    }

    TEST(JitAllocatorFormat, CoalescesOnlyAfterCheckingEachStart)
    {
        Json j = fixture();
        auto &fs = j["frequencies"];
        fs = {{0, 1}, {6, 1}, {8, 1000000000}};
        const std::vector<Frequency> expected{{0, 1}, {8, 1000000000}};
        EXPECT_EQ(expected, parse_problem(j.dump()).frequencies);
        for(int start: {4, 6, 7})
        {
            fs[2][0] = start;
            EXPECT_THROW(parse_problem(j.dump()), FormatError);
        }
        fs = {{0, 1000000001}};
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
        fs = Json::array();
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
    }

    TEST(JitAllocatorFormat, DecodesMixedActionsBeforeCheckingLegality)
    {
        Json j = fixture();
        EXPECT_TRUE(parse_problem(j.dump()).actions.empty());
        j["actions"] = Json::array();
        EXPECT_TRUE(parse_problem(j.dump()).actions.empty());
        const auto max = std::numeric_limits<uint64_t>::max();
        j["actions"].push_back({{"split",
                                 {{"bundle", {"result", 10}},
                                  {"slice", max},
                                  {"index", max},
                                  {"transfer", nullptr}}}});
        j["actions"].push_back({{"place",
                                 {{"bundle", {"result", 10}},
                                  {"slice", 0},
                                  {"location", "xstack0"}}}});
        j["actions"].push_back(
            {{"place",
              {{"bundle", {"result", 10}},
               {"slice", 1},
               {"location", {{"spill", max}, {"size", 8}}}}}});
        const Problem problem = parse_problem(j.dump());
        ASSERT_EQ(3u, problem.actions.size());
        const Action &first = problem.actions.front();
        EXPECT_EQ(
            OccurrenceAnchor::result(InstructionId(10)),
            problem.packed.bundle(first.bundle).occurrences.front().anchor);
        EXPECT_EQ(max, first.slice);
        const auto &cut = std::get<SplitAction>(first.operation);
        EXPECT_EQ(max, cut.index);
        EXPECT_FALSE(cut.transfer);
        const auto &fixed =
            std::get<PlacementRequest>(problem.actions[1].operation);
        EXPECT_EQ((StackExtent{{StackLocationKind::IncomingParameter, -8}, 8}),
                  std::get<StackExtent>(fixed));
        const auto &request =
            std::get<PlacementRequest>(problem.actions[2].operation);
        const auto spill = std::get<SpillRequest>(request);
        EXPECT_EQ(max, spill.index);
        EXPECT_EQ(8u, spill.size);
    }

    TEST(JitAllocatorFormat, ChecksPlacementAgainstPackedBundle)
    {
        Json j = fixture();
        j["actions"] = Json::parse(
            R"([{"place":{"bundle":["result",10],"slice":0,"location":"x0"}}])");
        auto &body = j["actions"][0]["place"];
        EXPECT_NO_THROW(parse_problem(j.dump()));
        // Result 12 is part of the bundle that starts with result 10.
        body["bundle"][1] = 12;
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
        body["bundle"][1] = 10;
        for(const char *bad: {"t0", "d0", "x01", "xstack1", "any_register"})
        {
            body["location"] = bad;
            EXPECT_THROW(parse_problem(j.dump()), FormatError);
        }
        for(const char *bad: {R"({"spill":0})", R"({"spill":-1,"size":8})",
                              R"({"spill":0,"size":8,"extra":1})"})
        {
            body["location"] = Json::parse(bad);
            EXPECT_THROW(parse_problem(j.dump()), FormatError);
        }
    }

    TEST(JitAllocatorFormat, RejectMalformedSplitActions)
    {
        Json j = fixture();
        for(const char *bad:
            {"null", "{}", R"([{"place":{}}])",
             R"([{"split":{"bundle":["result",10],"slice":0,"index":1}}])",
             R"([{"split":{"bundle":["result",10],"slice":0,"index":1,"transfer":-1}}])"})
        {
            j["actions"] = Json::parse(bad);
            EXPECT_THROW(parse_problem(j.dump()), FormatError);
        }
    }

    TEST(JitAllocatorFormat, RejectsMalformedProblemAndConnections)
    {
        EXPECT_THROW(parse_problem("{"), FormatError);
        Json j = fixture();
        auto &reuse = j["connections"][2];
        reuse[0] = "block_edge";
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
        reuse[0] = "same_as_input";
        reuse[2][1] = 12;
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
        reuse[2][1] = 13;
        reuse[1][0] = "edge_argument";
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
        reuse[1][0] = "operand";
        j["unexpected"] = 1;
        EXPECT_THROW(parse_problem(j.dump()), FormatError);
    }

    TEST(JitAllocatorFormat, ChecksTypedLocations)
    {
        Json j = fixture("allocation-reload");
        auto &range = j["live_ranges"][0];
        auto &cell = j["target"]["fixed_cells"][0];
        auto &use = range["occurrences"][1]["requirement"];
        for(const auto &[name, letter]: {std::pair{"gpr32_raw", "w"},
                                         {"gpr64_raw", "x"},
                                         {"gpr64_tagged", "t"},
                                         {"simd64", "d"},
                                         {"simd128", "q"}})
        {
            range["type"] = name;
            cell["size"] = *letter == 'w' ? 4 : *letter == 'q' ? 16 : 8;
            range["occurrences"][0]["requirement"] =
                std::string(letter) + "stack0";
            use = std::string(letter) + "0";
            EXPECT_NO_THROW(parse_problem(j.dump()));
        }
        for(const char *bad:
            {"x0", "q30", "q31", "q64", "q01", "qstack1", "q", "q-1"})
        {
            use = bad;
            EXPECT_THROW(parse_problem(j.dump()), FormatError);
        }
    }
}  // namespace cl::jit::regalloc::differential
