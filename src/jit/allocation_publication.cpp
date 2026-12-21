#include "jit/allocation_publication.h"

#include "bytecode/code_object.h"
#include "jit/compilation_storage.h"
#include "jit/register_allocator_internal.h"
#include "runtime/fatal.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <utility>

namespace cl::jit
{
    Result<AllocationFrameLayout, RegisterAllocationError>
    AllocationFrameLayout::create(const ControlFlowGraph &graph,
                                  uint32_t spill_slot_count)
    {
        uint32_t ordinary_extent = 0;
        if(spill_slot_count != 0)
        {
            if(!graph.bytecode_state_order().has_value())
            {
                return Result<AllocationFrameLayout, RegisterAllocationError>::
                    error(RegisterAllocationError::MissingBytecodeStateOrder);
            }
            const BytecodeStateOrder &order = *graph.bytecode_state_order();
            ordinary_extent = round_up_to_abi_alignment(order.n_locals() +
                                                        order.n_temporaries());
        }

        return Result<AllocationFrameLayout, RegisterAllocationError>::ok(
            AllocationFrameLayout(ordinary_extent, spill_slot_count));
    }

    PhysicalLocation
    AllocationFrameLayout::resolve(ProgramLocation location) const
    {
        if(location.is_physical())
        {
            return location.physical();
        }
        uint32_t slot = location.spill_slot().value();
        assert(slot < spill_slot_count_);
        return PhysicalLocation::stack(
            StackLocation(StackLocationKind::SpillSlot,
                          -int32_t(ordinary_extent_ + slot + 1)));
    }

    std::vector<BundleId>
    index_occurrence_bundles(const PreparedAllocationProblem &problem,
                             const RegisterAllocationResult &allocation)
    {
        std::vector<std::vector<std::pair<LivenessRange, BundleId>>>
            fragments_by_live_range(problem.live_ranges().size());
        for(size_t index = 0; index < allocation.bundles().size(); ++index)
        {
            for(const BundleFragment &fragment:
                allocation.bundles()[index].fragments)
            {
                fragments_by_live_range[fragment.source.value()].push_back(
                    {fragment.range, BundleId(static_cast<uint32_t>(index))});
            }
        }
        for(auto &fragments: fragments_by_live_range)
        {
            std::ranges::sort(fragments, {}, [](const auto &fragment) {
                return fragment.first.start;
            });
        }

        std::vector<BundleId> bundle_by_occurrence;
        bundle_by_occurrence.reserve(problem.occurrences().size());
        for(const Occurrence &occurrence: problem.occurrences())
        {
            const auto &fragments =
                fragments_by_live_range[occurrence.live_range.value()];
            auto found = std::ranges::upper_bound(
                fragments, occurrence.minimum_coverage.start, {},
                [](const auto &fragment) { return fragment.first.start; });
            if(found == fragments.begin())
            {
                fatal("JIT occurrence is covered by no materialized "
                      "bundle");
            }
            --found;
            if(!found->first.contains(occurrence.minimum_coverage))
            {
                fatal("JIT occurrence is covered by no materialized "
                      "bundle");
            }
            bundle_by_occurrence.push_back(found->second);
        }
        return bundle_by_occurrence;
    }

    TransferSequence ResolvedTransferSchedule::lookup(TransferPoint point) const
    {
        TransferSequence sequence;
        auto found = points_.find(point);
        if(found != points_.end())
        {
            for(const auto &phase: found->second)
            {
                if(!phase.empty())
                {
                    sequence.emplace_back(phase);
                }
            }
        }
        return sequence;
    }

    PublishedAllocation
    publish_allocation(const PreparedAllocationProblem &problem,
                       const RegisterAllocationResult &allocation,
                       const AllocationFrameLayout &layout)
    {
        ResolvedTransferSchedule schedule;
        auto resolve = [&](BundleId id) {
            return layout.resolve(allocation.locations().location_for(id));
        };
        for(const BundleTransferSet &set: allocation.transfers().sets())
        {
            assert(set.phase == TransferPhase::Regular);
            auto &phase =
                schedule.points_[set.point][static_cast<size_t>(set.phase)];
            phase.reserve(set.transfers.size());
            for(const BundleTransfer &transfer: set.transfers)
            {
                RegisterClass cls =
                    allocation.bundles()[transfer.source.value()]
                        .register_class;
                assert(cls == allocation.bundles()[transfer.destination.value()]
                                  .register_class);
                phase.push_back({cls, resolve(transfer.source),
                                 resolve(transfer.destination)});
            }
        }

        const auto bundles = index_occurrence_bundles(problem, allocation);
        const auto &occurrences = problem.occurrences();
        LocationAssignmentsBuilder defaults;
        for(size_t i = 0; i < occurrences.size(); ++i)
        {
            const auto &anchor = occurrences[i].anchor;
            switch(anchor.kind())
            {
                case OccurrenceAnchor::Kind::InstructionResult:
                    defaults.assign(anchor.instruction_id(),
                                    resolve(bundles[i]));
                    break;
                case OccurrenceAnchor::Kind::InstructionTemporary:
                    defaults.assign(anchor.instruction_id(), anchor.index(),
                                    resolve(bundles[i]));
                    break;
                case OccurrenceAnchor::Kind::InstructionOperand:
                case OccurrenceAnchor::Kind::BlockEdgeArgument:
                    break;
            }
        }

        OccurrenceAssignments assignments(std::move(defaults).finalize());
        // A fixed copy reads the covering bundle but the instruction reads
        // the destination register. Seed those inputs before handling splits.
        for(const FixedOperandCopyFixup &copy:
            allocation.fixed_operand_copies())
        {
            const auto &anchor = occurrences[copy.source.value()].anchor;
            assert(anchor.kind() == OccurrenceAnchor::Kind::InstructionOperand);
            auto point =
                TransferPoint::before_instruction(anchor.instruction_id());
            auto &phase = schedule.points_[point][static_cast<size_t>(
                TransferPhase::FixedOperandCopy)];
            BundleId source = bundles[copy.source.value()];
            auto destination = PhysicalLocation::reg(copy.destination);
            phase.push_back(
                {allocation.bundles()[source.value()].register_class,
                 resolve(source), destination});
            assignments.input_overrides_.emplace(
                std::pair{anchor.instruction_id(), anchor.index()},
                destination);
        }

        for(size_t i = 0; i < occurrences.size(); ++i)
        {
            const Occurrence &use = occurrences[i];
            if(use.anchor.kind() != OccurrenceAnchor::Kind::InstructionOperand)
            {
                continue;
            }
            const auto &range = problem.live_ranges()[use.live_range.value()];
            auto instruction = range.block->storage()->instruction(
                use.anchor.instruction_id());
            auto fallback =
                assignments.default_input(instruction, use.anchor.index());
            auto key =
                std::pair{use.anchor.instruction_id(), use.anchor.index()};
            auto &overrides = assignments.input_overrides_;
            auto fixed = overrides.find(key);
            if(fixed != overrides.end())
            {
                if(fixed->second.exactly_matches(fallback))
                {
                    overrides.erase(fixed);
                }
                continue;
            }
            auto location = resolve(bundles[i]);
            if(!location.exactly_matches(fallback))
            {
                overrides.emplace(key, location);
            }
        }
        return PublishedAllocation(std::move(schedule), std::move(assignments),
                                   layout.managed_frame_spill_extent());
    }
}  // namespace cl::jit
