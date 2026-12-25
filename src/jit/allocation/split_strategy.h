#ifndef CL_JIT_ALLOCATION_SPLIT_STRATEGY_H
#define CL_JIT_ALLOCATION_SPLIT_STRATEGY_H

#include "jit/allocation/split.h"

#include <cassert>
#include <variant>

namespace cl::jit::allocation
{
    // The first incompatible occurrence ends the longest compatible prefix.
    inline Cut constraint_cut(const Bundle &bundle, const Slice &slice)
    {
        const auto &conflict = std::get<Incompatible>(slice.requirement);
        assert(slice.bounds.begin_idx < conflict.index &&
               conflict.index < slice.bounds.end_idx);
        return cut_before(bundle, conflict.index);
    }
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_SPLIT_STRATEGY_H
