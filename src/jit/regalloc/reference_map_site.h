#ifndef CL_JIT_REGALLOC_REFERENCE_MAP_SITE_H
#define CL_JIT_REGALLOC_REFERENCE_MAP_SITE_H

#include "jit/reference_map.h"
#include "jit/regalloc/problem.h"

namespace cl::jit::regalloc
{
    // One surviving stop, recorded at its Early position.
    struct ReferenceMapSite
    {
        Position position;
        ReferenceMapId id;
    };
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_REFERENCE_MAP_SITE_H
