#ifndef CL_JIT_REGALLOC_LIVE_RANGE_SCANNER_H
#define CL_JIT_REGALLOC_LIVE_RANGE_SCANNER_H

#include "jit/regalloc/frequency.h"
#include "jit/regalloc/reference_map_site.h"
#include "jit/register_allocation_error.h"
#include "util/result.h"

#include <vector>

namespace cl::jit
{
    class AllocationConstraints;
    class ControlFlowGraph;
}  // namespace cl::jit

namespace cl::jit::regalloc
{
    struct ScanResult
    {
        LiveRangeScan scan;
        std::vector<Frequency> frequencies;
        std::vector<ReferenceMapSite> reference_map_sites;
    };

    // Scan a published MachineSSA graph. The result owns all endpoints.
    Result<ScanResult, RegisterAllocationError>
    scan_live_ranges(const ControlFlowGraph &graph,
                     const AllocationConstraints &constraints);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_LIVE_RANGE_SCANNER_H
