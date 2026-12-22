#ifndef CL_MATERIALIZER_DIFFERENTIAL_FORMAT_H
#define CL_MATERIALIZER_DIFFERENTIAL_FORMAT_H

#include "jit/cfg_materializer.h"
#include "verification.h"

#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace cl::jit::differential
{
    // After parsing, keep the phases unchanged. The schedule borrows them
    // and each summary describes a complete position, including any entry
    // prefix on the first instruction or exit prefix on each outgoing arm.
    struct FixtureInstruction
    {
        uint64_t id;
        Sequence before;
        Summary summary{};
    };

    struct FixtureEdge
    {
        uint64_t target;
        Sequence transfers;
        Summary summary{};
    };

    struct FixtureTerminator
    {
        uint64_t id;
        Sequence before;
        Sequence exit;
        // Zero for a terminal, one for an unconditional branch, otherwise
        // the true and false arms in that order, even for equal targets.
        std::vector<FixtureEdge> edges;
        Summary summary{};
    };

    struct FixtureBlock
    {
        uint64_t id;
        Sequence entry;
        std::vector<FixtureInstruction> body;
        FixtureTerminator terminator;
    };

    struct Fixture
    {
        MaterializationScratch scratch;
        std::vector<StackLocation> slots;
        std::vector<FixtureBlock> blocks;
    };

    class FormatError : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    Fixture parse_fixture(std::string_view text);
}  // namespace cl::jit::differential

#endif  // CL_MATERIALIZER_DIFFERENTIAL_FORMAT_H
