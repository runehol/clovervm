#include "jit/allocation_publication.h"

#include "bytecode/code_object.h"
#include "jit/compilation_storage.h"
#include "jit/regalloc/numbering.h"
#include "jit/regalloc/publication.h"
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
            const uint64_t ordinary =
                uint64_t(order.n_locals()) + order.n_temporaries();
            // The lowest spill displacement may be exactly INT32_MIN.
            constexpr uint64_t max_slots = (uint64_t{1} << 31) / sizeof(Value);
            if(ordinary > max_slots)
                return Result<AllocationFrameLayout, RegisterAllocationError>::
                    error(RegisterAllocationError::FrameOffsetOverflow);
            ordinary_extent =
                round_up_to_abi_alignment(static_cast<uint32_t>(ordinary));
            if(uint64_t(ordinary_extent) + spill_slot_count > max_slots)
                return Result<AllocationFrameLayout, RegisterAllocationError>::
                    error(RegisterAllocationError::FrameOffsetOverflow);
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
        return PhysicalLocation::stack(StackLocation(
            StackLocationKind::SpillSlot,
            static_cast<int32_t>(-int64_t(ordinary_extent_ + slot + 1) *
                                 static_cast<int64_t>(sizeof(Value)))));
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

    RegisterTransferSchedule RegisterTransferSchedule::attach_transfers(
        const ControlFlowGraph &graph, regalloc::RegisterTransferPlan &&plan)
    {
        RegisterTransferSchedule schedule;
        auto split = plan.splits.begin();
        regalloc::for_each_numbered_block(
            graph,
            [&](const Block &block, const regalloc::BlockPositions &positions) {
                // Only branching blocks include their exit in [start, stop).
                while(split != plan.splits.end() &&
                      split->first < positions.stop)
                {
                    auto &[position, transfers] = *split;
                    if(position == positions.exit)
                        schedule.exits_[block.id()].regular =
                            std::move(transfers);
                    else
                    {
                        const size_t index =
                            positions.instruction_index(position);
                        const InstructionId id = block.instruction_ids()[index];
                        schedule.instructions_[id].regular =
                            std::move(transfers);
                    }
                    ++split;
                }
            });
        assert(split == plan.splits.end());

        for(auto &[id, transfers]: plan.edges)
            schedule.edges_[id].regular = std::move(transfers);
        return schedule;
    }

    RegisterTransferSchedule::Phases &
    RegisterTransferSchedule::phases_for(TransferPoint point)
    {
        using enum TransferPoint::Kind;
        switch(point.kind())
        {
            case BeforeInstruction:
                return instructions_[point.instruction_id()];
            case BlockEntry:
                return entries_[point.block()->id()];
            case BlockExit:
                return exits_[point.block()->id()];
            case BlockEdge:
                return edges_[point.edge()->id()];
        }
        __builtin_unreachable();
    }

    PublishedAllocation
    publish_allocation(const PreparedAllocationProblem &problem,
                       const RegisterAllocationResult &allocation,
                       const AllocationFrameLayout &layout)
    {
        RegisterTransferSchedule schedule;
        auto resolve = [&](BundleId id) {
            return layout.resolve(allocation.locations().location_for(id));
        };
        for(const BundleTransferSet &set: allocation.transfers().sets())
        {
            ParallelTransfer &regular = schedule.phases_for(set.point).regular;
            regular.reserve(set.transfers.size());
            for(const BundleTransfer &transfer: set.transfers)
            {
                RegisterClass cls =
                    allocation.bundles()[transfer.source.value()]
                        .register_class;
                assert(cls == allocation.bundles()[transfer.destination.value()]
                                  .register_class);
                regular.push_back({allocation_type_64(cls),
                                   resolve(transfer.source),
                                   resolve(transfer.destination)});
            }
        }

        const auto bundles = index_occurrence_bundles(problem, allocation);
        const auto &occurrences = problem.occurrences();
        OccurrenceAssignments assignments;
        for(size_t i = 0; i < occurrences.size(); ++i)
        {
            const auto &anchor = occurrences[i].anchor;
            switch(anchor.kind())
            {
                case OccurrenceAnchor::Kind::InstructionResult:
                    assignments.assign_result(anchor.instruction_id(),
                                              resolve(bundles[i]));
                    break;
                case OccurrenceAnchor::Kind::InstructionTemporary:
                    assignments.assign_temporary(anchor.instruction_id(),
                                                 anchor.index(),
                                                 resolve(bundles[i]));
                    break;
                case OccurrenceAnchor::Kind::InstructionOperand:
                case OccurrenceAnchor::Kind::BlockEdgeArgument:
                    break;
            }
        }

        auto assign_input = [&](const Occurrence &use,
                                PhysicalLocation location) {
            const auto &range = problem.live_ranges()[use.live_range.value()];
            Instruction instruction = range.block->storage()->instruction(
                use.anchor.instruction_id());
            assignments.assign_input(instruction, use.anchor.index(), location);
        };
        for(size_t i = 0; i < occurrences.size(); ++i)
        {
            const Occurrence &use = occurrences[i];
            if(use.anchor.kind() == OccurrenceAnchor::Kind::InstructionOperand)
            {
                assign_input(use, resolve(bundles[i]));
            }
        }

        // A fixed copy reads the covering bundle, but the instruction
        // reads the destination register. Apply that assignment last.
        for(const FixedOperandCopyFixup &copy:
            allocation.fixed_operand_copies())
        {
            const Occurrence &use = occurrences[copy.source.value()];
            const auto &anchor = use.anchor;
            assert(anchor.kind() == OccurrenceAnchor::Kind::InstructionOperand);
            BundleId source = bundles[copy.source.value()];
            auto destination = PhysicalLocation::reg(copy.destination);
            schedule.instructions_[anchor.instruction_id()]
                .fixed_operand_copies.push_back(
                    {allocation_type_64(
                         allocation.bundles()[source.value()].register_class),
                     resolve(source), destination});
            assign_input(use, destination);
        }
        return PublishedAllocation(std::move(schedule), std::move(assignments),
                                   layout.managed_frame_spill_extent());
    }
}  // namespace cl::jit
