#ifndef CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H
#define CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H

#include "placement.h"

#include "jit/allocation/live_range_scanner.h"
#include "jit/allocation/problem.h"
#include "jit/transfer_storage.h"

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace cl::jit::allocation::differential
{
    struct SplitAction
    {
        uint64_t index;
        std::optional<Position> transfer;
    };

    struct Action
    {
        BundleId bundle;
        uint64_t slice;
        std::variant<SplitAction, PlacementRequest> operation;
    };

    struct Problem
    {
        AllocationTarget target;
        std::vector<StackExtent> fixed_cells;
        std::vector<Frequency> frequencies;
        LiveRangeScan scan;
        PackedProblem packed;
        std::vector<Action> actions;
        int32_t spill_boundary = 0;
    };

    struct FormatError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    struct TypeName
    {
        AllocationType type;
        const char *name;
        char prefix;
    };

    TypeName type_name(AllocationType type);

    nlohmann::json encode_anchor(OccurrenceAnchor anchor);
    std::string encode_location(const std::vector<StackExtent> &cells,
                                AllocationType type, PhysicalLocation location);

    // Preserve the caller's packing order. Only referenced fixed cells
    // are part of the exported allocation problem.
    std::string serialize_problem(const AllocationTarget &target,
                                  const ScanResult &result);

    // Decode version 1 problems with optional place and split actions. Resolve
    // bundle anchors after packing and check slice indices when each action
    // runs.
    Problem parse_problem(std::string_view text);
}  // namespace cl::jit::allocation::differential

#endif  // CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H
