#ifndef CL_JIT_ALLOCATION_LIVE_RANGE_SCANNER_H
#define CL_JIT_ALLOCATION_LIVE_RANGE_SCANNER_H

#include "jit/allocation/frequency.h"
#include "util/result.h"

#include <cstdint>
#include <vector>

namespace cl::jit
{
    class AllocationConstraints;
    class ControlFlowGraph;
    enum class RegisterAllocationError : uint8_t;
}  // namespace cl::jit

namespace cl::jit::allocation
{
    struct ScanResult
    {
        LiveRangeScan scan;
        std::vector<Frequency> frequencies;
    };

    // Scan a published MachineSSA graph. The result owns all endpoints.
    Result<ScanResult, RegisterAllocationError>
    scan_live_ranges(const ControlFlowGraph &graph,
                     const AllocationConstraints &constraints);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_LIVE_RANGE_SCANNER_H
