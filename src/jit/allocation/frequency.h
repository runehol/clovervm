#ifndef CL_JIT_ALLOCATION_FREQUENCY_H
#define CL_JIT_ALLOCATION_FREQUENCY_H

#include "jit/allocation/problem.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <span>
#include <vector>

namespace cl::jit::allocation
{
    // Effective from start up to the next entry. Loop depth is capped at nine.
    struct Frequency
    {
        Position start;
        uint64_t frequency;
        friend bool operator==(Frequency, Frequency) = default;
    };

    constexpr uint64_t block_frequency(uint32_t loop_depth)
    {
        uint64_t frequency = 1;
        const uint32_t depth = std::min(loop_depth, uint32_t{9});
        for(uint32_t i = 0; i < depth; ++i)
            frequency *= 10;
        return frequency;
    }

    inline void append_frequency(std::vector<Frequency> &frequencies,
                                 Position start, uint64_t frequency)
    {
        assert(frequencies.empty() ? start == 0
                                   : frequencies.back().start < start);
        if(frequencies.empty() || frequencies.back().frequency != frequency)
            frequencies.push_back({start, frequency});
    }

    // Sorted intervals start at zero and cover every position, including gaps
    // between occurrences where a split transfer may be placed.
    inline uint64_t frequency_at(std::span<const Frequency> frequencies,
                                 Position position)
    {
        const auto next = std::ranges::upper_bound(frequencies, position, {},
                                                   &Frequency::start);
        assert(next != frequencies.begin());
        return (next - 1)->frequency;
    }
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_FREQUENCY_H
