#ifndef CL_JIT_ALLOCATION_FREQUENCY_H
#define CL_JIT_ALLOCATION_FREQUENCY_H

#include "jit/allocation/problem.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <span>

namespace cl::jit::allocation
{
    // Effective from start up to the next entry. Loop depth is capped at nine.
    struct Frequency
    {
        Position start;
        uint64_t frequency;
        friend bool operator==(Frequency, Frequency) = default;
    };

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
