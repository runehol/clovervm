#include "format.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>

namespace cl::jit::differential
{
    namespace
    {
        constexpr std::string_view input = R"({
          "version":1,
          "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
          "stack_slots":[{"kind":"spill_slot","offset":-1},{"kind":"incoming_parameter","offset":2}],
          "blocks":[{"id":8,"entry":[[["x1","xstack0"]]],"body":[],
            "terminator":{"kind":"conditional_branch","id":8,"before":[[["x2","x1"]]],
              "exit":[],"true":{"target":8,"transfers":[[["vstack0","v0"]]]},
              "false":{"target":8,"transfers":[[["x0","xstack0"]]]}}}]
        })";

        std::string change(std::string_view from, std::string_view to)
        {
            std::string text(input);
            text.replace(text.find(from), from.size(), to);
            return text;
        }

        void reject(std::string_view from, std::string_view to,
                    std::string_view message)
        {
            SCOPED_TRACE(std::string(to));
            try
            {
                parse_fixture(change(from, to));
                FAIL() << "accepted invalid fixture";
            }
            catch(const FormatError &e)
            {
                EXPECT_NE(std::string_view(e.what()).find(message),
                          std::string_view::npos)
                    << e.what();
            }
        }
    }  // namespace

    TEST(JitMaterializerFormat, SharedExampleResolvesOperandsAndPreservesOrder)
    {
        std::ifstream file(
            "tests/materializer_differential/fixtures/example.json");
        ASSERT_TRUE(file);
        auto fixture = parse_fixture(
            std::string(std::istreambuf_iterator<char>(file), {}));
        EXPECT_EQ(fixture.scratch.gpr.saved,
                  PhysicalRegister(RegisterClass::GPR, 16));
        EXPECT_EQ(fixture.scratch.simd.temporary,
                  PhysicalRegister(RegisterClass::SIMD, 31));
        ASSERT_EQ(3u, fixture.blocks.size());
        const auto &first = fixture.blocks[0];
        EXPECT_EQ(0u, first.id);
        ASSERT_EQ(1u, first.entry.size());
        const auto &phase = first.entry.front();
        ASSERT_EQ(2u, phase.size());
        EXPECT_EQ(RegisterClass::GPR, phase[0].register_class);
        EXPECT_EQ(StackLocationKind::SpillSlot, phase[0].source.stack().kind());
        EXPECT_EQ(-7, phase[0].source.stack().frame_offset());
        EXPECT_EQ(PhysicalRegister(RegisterClass::GPR, 0),
                  phase[0].destination.reg());
        EXPECT_EQ(RegisterClass::SIMD, phase[1].register_class);
        EXPECT_EQ(StackLocationKind::LocalOrTemporary,
                  phase[1].source.stack().kind());
        EXPECT_EQ(-2, phase[1].source.stack().frame_offset());
        EXPECT_EQ(PhysicalRegister(RegisterClass::SIMD, 0),
                  phase[1].destination.reg());
        ASSERT_EQ(2u, first.body.size());
        EXPECT_TRUE(first.body[0].before.empty());
        EXPECT_EQ(1u, first.body[1].id);
        const auto &before = first.body[1].before;
        ASSERT_EQ(2u, before.size());
        ASSERT_EQ(1u, before[0].size());
        ASSERT_EQ(1u, before[1].size());
        EXPECT_EQ(2u, before[0][0].destination.reg().number());
        EXPECT_EQ(before[0][0].destination, before[1][0].source);
        EXPECT_EQ(3u, before[1][0].destination.reg().number());
        const auto &arms = first.terminator.edges;
        ASSERT_EQ(2u, arms.size());
        EXPECT_EQ(1u, arms[0].target);
        EXPECT_EQ(arms[0].target, arms[1].target);
        ASSERT_EQ(1u, arms[0].transfers.size());
        ASSERT_EQ(2u, arms[0].transfers[0].size());
        EXPECT_EQ(0u, arms[0].transfers[0][0].destination.reg().number());
        EXPECT_EQ(1u, arms[0].transfers[0][1].destination.reg().number());
        EXPECT_TRUE(arms[1].transfers.empty());
        ASSERT_EQ(1u, fixture.blocks[1].terminator.edges.size());
        EXPECT_EQ(2u, fixture.blocks[1].terminator.edges[0].target);
        EXPECT_TRUE(fixture.blocks[2].terminator.edges.empty());
    }

    TEST(JitMaterializerFormat, ValidatesStructureAndGlobalIdentities)
    {
        EXPECT_THROW(parse_fixture("{"), FormatError);
        reject("\"version\":1", "\"version\":2", "unsupported version");
        reject("\"version\":1", "\"version\":true", "nonnegative integer");
        reject("\"id\":8", "\"id\":-1", "nonnegative integer");
        reject("\"id\":8", "\"id\":1.5", "nonnegative integer");
        reject("\"body\":[]", "\"body\":{}", "expected array");
        reject("\"entry\"", "\"unknown\"", "missing field");
        reject("\"body\":[]", "\"body\":[],\"extra\":1", "unexpected field");
        reject("conditional_branch", "branch", "unknown terminator");
        reject("conditional_branch", "terminal", "unexpected field");
        reject("\"target\":8", "\"target\":7", "unknown branch target");
        reject(
            "\"blocks\":[",
            R"("blocks":[{"id":8,"entry":[],"body":[],"terminator":{"kind":"terminal","id":7,"before":[]}},)",
            "duplicate block");
        reject(
            "\"blocks\":[",
            R"("blocks":[{"id":7,"entry":[],"body":[],"terminator":{"kind":"terminal","id":8,"before":[]}},)",
            "duplicate instruction");
        reject("\"body\":[]", R"("body":[{"id":8,"before":[]}])",
               "duplicate instruction");
        reject(input.substr(input.find("\"blocks\":")), "\"blocks\":[]}",
               "at least one block");
    }

    TEST(JitMaterializerFormat, ChecksConfigurationBeforeNarrowing)
    {
        reject("temporary\":17", "temporary\":16", "distinct scratch");
        reject("saved\":30", "saved\":256", "register out of range");
        reject("incoming_parameter", "bad", "unknown stack kind");
        reject("offset\":2", "offset\":-1", "duplicate stack offset");
        for(auto n: {"-2147483649", "2147483648", "18446744073709551615",
                     "false", "1.5"})
            reject("offset\":2", std::string("offset\":") + n, "outside int32");
        auto limits = parse_fixture(change(
            R"({"kind":"spill_slot","offset":-1},{"kind":"incoming_parameter","offset":2})",
            R"({"kind":"outgoing_call_argument","offset":-2147483648},{"kind":"incoming_parameter","offset":2147483647})"));
        ASSERT_EQ(2u, limits.slots.size());
        EXPECT_EQ(std::numeric_limits<int32_t>::min(),
                  limits.slots[0].frame_offset());
        EXPECT_EQ(std::numeric_limits<int32_t>::max(),
                  limits.slots[1].frame_offset());
    }

    TEST(JitMaterializerFormat, ChecksLocationsAndParallelDestinations)
    {
        reject("xstack0", "xstack2", "unknown stack slot");
        for(auto name: {"v", "vstack", "v01", "vstack00", "vsaved", "v-1",
                        "v1junk", "v18446744073709551616"})
            reject("v0", name, "invalid location index");
        reject("x1", "x64", "register out of range");
        reject("x2", "x16", "reserved scratch");
        reject("v0", "v31", "reserved scratch");
        reject("x2", "v2", "cross-class");
        reject("v0", "xstack1", "cross-class");
        reject("x2", "z2", "invalid location class");
        reject(R"(["x2","x1"])", R"(["x2"])", "destination, source");
        reject(R"(["x2","x1"])", R"(["x2","x1"],["x2","x1"])",
               "duplicate destination");
        reject(R"(["x2","x1"])", R"(["xstack0","xstack1"],["xstack0","x2"])",
               "duplicate destination");
        auto fixture = parse_fixture(
            change(R"([[["x2","x1"]]])",
                   R"([[["x2","x2"],["x3","x2"]],[],[["x2","x1"]]])"));
        const auto &before = fixture.blocks.at(0).terminator.before;
        ASSERT_EQ(3u, before.size());
        EXPECT_EQ(2u, before[0].size());
        EXPECT_TRUE(before[1].empty());
    }

    TEST(JitMaterializerFormat, ChecksExactlyOneUninterruptedSequenceAtATime)
    {
        // Both arms use slot 0 differently, and entry uses it before the
        // branch.
        EXPECT_NO_THROW(parse_fixture(input));
        reject(R"(["x2","x1"])", R"(["v1","vstack0"])", "conflicting stack");
        reject(R"("body":[])",
               R"("body":[{"id":9,"before":[[["vstack0","v2"]]]}])",
               "conflicting stack");
        reject(R"("exit":[])", R"("exit":[[["xstack0","x3"]]])",
               "conflicting stack");
        reject(R"("exit":[])", R"("exit":[[["v1","vstack0"]]])",
               "conflicting stack");
        reject(R"(["x2","x1"])", R"(["xstack1","x2"]],[["v1","vstack1"])",
               "conflicting stack");
        EXPECT_NO_THROW(parse_fixture(change(
            R"("body":[])",
            R"("body":[{"id":9,"before":[]},{"id":10,"before":[[["vstack0","v2"]]]}])")));
    }
}  // namespace cl::jit::differential
