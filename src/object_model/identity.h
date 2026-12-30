#ifndef CL_IDENTITY_H
#define CL_IDENTITY_H

#include "builtin_types/float.h"
#include "object_model/value.h"

#include <bit>
#include <cstdint>

namespace cl
{
    // Python identity. Value equality still compares physical representations.
    // Keep the AArch64 IsComparison emitter in sync. Only exact builtin floats
    // have both pointer bits set, so no other pair requires a heap load.
    inline bool python_is(Value a, Value b)
    {
        if(a == b)
            return true;
        if((a.as.integer & b.as.integer & value_ptr_mask) !=
           value_identity_ptr_tag)
            return false;
        return std::bit_cast<uint64_t>(a.get_ptr<Float>()->value()) ==
               std::bit_cast<uint64_t>(b.get_ptr<Float>()->value());
    }
}  // namespace cl

#endif  // CL_IDENTITY_H
