#ifndef CL_JIT_ALLOCATION_LIVE_RANGE_SCANNER_H
#define CL_JIT_ALLOCATION_LIVE_RANGE_SCANNER_H

#include "jit/allocation/frequency.h"
#include "jit/allocation/numbering.h"
#include "jit/allocation_constraints.h"

#include <absl/container/flat_hash_map.h>

#include <cstdint>
#include <vector>

namespace cl::jit
{
    enum class RegisterAllocationError : uint8_t;
}  // namespace cl::jit

namespace cl::jit::allocation
{
    struct ScanResult
    {
        LiveRangeScan scan;
        std::vector<Frequency> frequencies;
    };

    // Temporary scanner state. Only the result survives edge matching.
    class LiveRangeScanner
    {
    public:
        struct EdgeArgument
        {
            LiveRangeOccurrence source;
            InstructionId parameter;
        };

        // The graph and its constraint overrides must outlive the scanner.
        LiveRangeScanner(const ControlFlowGraph &graph,
                         const AllocationConstraints &constraints);
        LiveRangeScanner(const ControlFlowGraph &,
                         AllocationConstraints &&) = delete;

        using Status = Result<void, RegisterAllocationError>;
        Status scan_blocks();

        ScanResult result;
        absl::flat_hash_map<InstructionId, LiveRangeOccurrence> parameters;
        std::vector<EdgeArgument> arguments;

    private:
        void begin_block(const Block &block, BlockPositions positions);
        void scan_edge_arguments(const Block &block, Position exit);
        void require_all_overrides_consumed() const;

        Status scan_instruction(Instruction instruction, Position position);
        void
        scan_reservations(const InstructionAllocationConstraints &constraints,
                          Position position);
        LiveRangeOccurrence add_range(AllocationType type, Position position,
                                      OccurrenceAnchor anchor,
                                      LocationRequirement requirement);
        void map_program_value(InstructionId definition, LiveRangeId range);
        const InstructionAllocationConstraints *take_override(InstructionId id);
        LiveRangeOccurrence define(Instruction instruction, Position position,
                                   LocationRequirement requirement);
        LiveRangeOccurrence use(InstructionId definition, Position position,
                                OccurrenceAnchor anchor,
                                LocationRequirement requirement);

        const ControlFlowGraph &graph_;
        absl::flat_hash_map<InstructionId,
                            const InstructionAllocationConstraints *>
            overrides_;
        absl::flat_hash_map<InstructionId, LiveRangeId> value_ranges_;
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_LIVE_RANGE_SCANNER_H
