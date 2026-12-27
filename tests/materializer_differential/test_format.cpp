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
          "version":3,
          "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
          "stack_slots":[{"kind":"spill_slot","byte_offset":-8},{"kind":"incoming_parameter","byte_offset":16}],
          "blocks":[{"id":8,"entry":[[["x1","xstack0"]]],"body":[],
            "terminator":{"kind":"conditional_branch","id":8,"before":[[["x2","x1"]]],
              "exit":[],"true":{"target":8,"transfers":[[["dstack0","d0"]]]},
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
        EXPECT_EQ(AllocationType::GPR64Raw, phase[0].type);
        EXPECT_EQ(StackLocationKind::SpillSlot, phase[0].source.stack().kind());
        EXPECT_EQ(-56, phase[0].source.stack().byte_offset());
        EXPECT_EQ(PhysicalRegister(RegisterClass::GPR, 0),
                  phase[0].destination.reg());
        EXPECT_EQ(AllocationType::SIMD64, phase[1].type);
        EXPECT_EQ(StackLocationKind::FrameHeader,
                  phase[1].source.stack().kind());
        EXPECT_EQ(16, phase[1].source.stack().byte_offset());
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
        reject("\"version\":3", "\"version\":2", "unsupported version");
        reject("\"version\":3", "\"version\":true", "nonnegative integer");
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
        EXPECT_NO_THROW(parse_fixture(
            change(R"("byte_offset":16)", R"("byte_offset":-8)")));
        reject(R"("incoming_parameter","byte_offset":16)",
               R"("spill_slot","byte_offset":-8)", "duplicate stack slot");
        for(auto n: {"-2147483649", "2147483648", "18446744073709551615",
                     "false", "1.5"})
            reject("byte_offset\":16", std::string("byte_offset\":") + n,
                   "outside int32");
        auto limits = parse_fixture(change(
            R"({"kind":"spill_slot","byte_offset":-8},{"kind":"incoming_parameter","byte_offset":16})",
            R"({"kind":"outgoing_call_argument","byte_offset":-2147483648},{"kind":"incoming_parameter","byte_offset":2147483647})"));
        ASSERT_EQ(2u, limits.slots.size());
        EXPECT_EQ(std::numeric_limits<int32_t>::min(),
                  limits.slots[0].byte_offset());
        EXPECT_EQ(std::numeric_limits<int32_t>::max(),
                  limits.slots[1].byte_offset());
    }

    TEST(JitMaterializerFormat, ChecksLocationsAndParallelDestinations)
    {
        reject("xstack0", "xstack2", "unknown stack slot");
        for(auto name: {"d", "dstack", "d01", "dstack00", "dsaved", "d-1",
                        "d1junk", "d18446744073709551616"})
            reject("d0", name, "invalid location index");
        reject("x1", "x64", "register out of range");
        reject("x2", "x16", "reserved scratch");
        reject("d0", "d31", "reserved scratch");
        reject("x2", "d2", "cross-class");
        reject("d0", "xstack1", "cross-class");
        reject("x2", "z2", "invalid location class");
        reject("d0", "v0", "invalid location class");
        reject("x1", "w1", "unsupported Machine copy width");
        reject("dstack0", "qstack0", "unsupported Machine copy width");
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

    TEST(JitMaterializerFormat, ChecksPartialOverlapAcrossPhases)
    {
        std::string text = change(R"("byte_offset":16)", R"("byte_offset":-4)");
        text.replace(text.find("incoming_parameter"),
                     sizeof("incoming_parameter") - 1, "spill_slot");
        auto replace = [&](std::string_view from, std::string_view to) {
            std::string fixture = text;
            fixture.replace(fixture.find(from), from.size(), to);
            return parse_fixture(fixture);
        };
        EXPECT_THROW(replace(R"(["x2","x1"])", R"(["x2","xstack1"])"),
                     FormatError);
        EXPECT_THROW(replace(R"("exit":[])", R"("exit":[[["x2","xstack1"]]])"),
                     FormatError);
        EXPECT_NO_THROW(replace(R"(["x0","xstack0"])", R"(["x0","xstack1"])"));
    }

    TEST(JitMaterializerFormat, SeparatesAreasWithEqualOffsets)
    {
        std::string text = change(R"("byte_offset":16)", R"("byte_offset":-8)");
        auto replace_entry = [&](std::string_view phase) {
            std::string fixture = text;
            constexpr std::string_view entry = R"(["x1","xstack0"])";
            fixture.replace(fixture.find(entry), entry.size(), phase);
            return parse_fixture(fixture);
        };
        EXPECT_NO_THROW(replace_entry(R"(["xstack0","x1"],["dstack1","d0"])"));
        EXPECT_NO_THROW(replace_entry(R"(["x1","xstack0"],["d0","dstack1"])"));
        EXPECT_THROW(replace_entry(R"(["xstack0","x1"],["dstack0","d0"])"),
                     FormatError);
        EXPECT_THROW(replace_entry(R"(["x1","xstack0"],["d0","dstack0"])"),
                     FormatError);
        EXPECT_THROW(replace_entry(R"(["xstack0","x1"]],[["d0","dstack0"])"),
                     FormatError);
        EXPECT_NO_THROW(replace_entry(
            R"(["xstack0","x1"],["d0","dstack0"]],[["x1","xstack0"])"));
    }

    TEST(JitMaterializerFormat, ChecksExactlyOneUninterruptedSequenceAtATime)
    {
        EXPECT_NO_THROW(parse_fixture(input));
        reject(R"(["x2","x1"])", R"(["d1","dstack0"])",
               "inconsistent allocation types");
        reject(R"("body":[])",
               R"("body":[{"id":9,"before":[[["d2","dstack0"]]]}])",
               "inconsistent allocation types");
        reject(R"("exit":[])", R"("exit":[[["dstack0","d3"]]])",
               "inconsistent allocation types");
        reject(R"("exit":[])", R"("exit":[[["d1","dstack0"]]])",
               "inconsistent allocation types");
        // Later overwrites cannot hide an invalid intermediate read.
        reject(R"(["x2","x1"])",
               R"(["xstack1","x2"]],[["d1","dstack1"]],[["d1","d2"])",
               "inconsistent allocation types");
        EXPECT_NO_THROW(parse_fixture(change(
            R"("body":[])",
            R"("body":[{"id":9,"before":[]},{"id":10,"before":[[["d2","dstack0"]]]}])")));
        // Only the true arm overwrites the GPR slot with a SIMD value.
        EXPECT_NO_THROW(parse_fixture(
            change(R"("exit":[])", R"("exit":[[["xstack0","x3"]]])")));
    }
}  // namespace cl::jit::differential
