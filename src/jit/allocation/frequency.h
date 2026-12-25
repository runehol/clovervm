#ifndef CL_JIT_ALLOCATION_FREQUENCY_H
#define CL_JIT_ALLOCATION_FREQUENCY_H

#include "jit/allocation/problem.h"

#include <cstdint>

namespace cl::jit::allocation
{
    // Effective from start up to the next entry. Loop depth is capped at nine.
    struct Frequency
    {
        Position start;
        uint64_t frequency;
        friend bool operator==(Frequency, Frequency) = default;
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_FREQUENCY_H
