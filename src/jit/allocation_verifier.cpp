#include "jit/register_allocator.h"

#include "bytecode/code_object.h"
#include "jit/allocation_publication.h"
#include "jit/compilation_storage.h"
#include "jit/transfer_storage.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/inlined_vector.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_set>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using ProgramValueRangeMap =
            absl::flat_hash_map<InstructionId, LiveRangeId>;

        struct InstructionPosition
        {
            const Block *block;
            LivenessPosition early;
            LivenessPosition late;
        };

        bool occurrence_is_fixed(
            const LiveRange &live_range, OccurrenceId occurrence,
            const std::vector<FixedLocationConstraint> &fixed_constraints)
        {
            for(FixedConstraintId fixed_id: live_range.fixed_constraints)
            {
                if(fixed_constraints[fixed_id.value()].occurrence == occurrence)
                {
                    return true;
                }
            }
            return false;
        }

        std::optional<InstructionId>
        instruction_operand_definition(Instruction instruction,
                                       size_t operand_index)
        {
            std::optional<InstructionId> result;
            visit_operand_references(
                instruction, [&](uint32_t index, OperandClass operand_class,
                                 ValueRepresentationRequirement,
                                 InstructionId operand_definition) {
                    if(operand_class != OperandClass::Snapshot &&
                       index == operand_index)
                    {
                        result = operand_definition;
                    }
                });
            return result;
        }

        bool forwarding_definition_matches_source(
            Instruction instruction, LiveRangeId live_range,
            const ProgramValueRangeMap &program_value_ranges)
        {
            const InstructionFamilyMetadata &metadata =
                instruction_kind_metadata(instruction.kind());
            if(metadata.fixed_operand_count == 0)
            {
                return false;
            }
            std::optional<InstructionId> source =
                instruction_operand_definition(instruction, 0);
            if(!source.has_value())
            {
                return false;
            }
            auto source_range = program_value_ranges.find(*source);
            return source_range != program_value_ranges.end() &&
                   source_range->second == live_range &&
                   instruction.storage()
                           ->instruction(*source)
                           .value_representation() ==
                       instruction.value_representation();
        }

        bool bundle_covers_occurrence(const LiveBundle &bundle,
                                      const PreparedAllocationProblem &problem,
                                      OccurrenceId occurrence_id)
        {
            const Occurrence &occurrence =
                problem.occurrences()[occurrence_id.value()];
            return std::ranges::any_of(
                bundle.fragments, [&](const BundleFragment &fragment) {
                    return fragment.source == occurrence.live_range &&
                           fragment.range.contains(occurrence.minimum_coverage);
                });
        }
    }  // namespace

    void verify_prepared_allocation(const PreparedAllocationProblem &problem)
    {
        absl::flat_hash_map<const Block *, LivenessRange> block_ranges;
        absl::flat_hash_map<InstructionId, LivenessPosition>
            parameter_positions;
        absl::flat_hash_map<InstructionId, InstructionPosition>
            instruction_positions;

        LivenessPosition expected_block_start(0);
        for(const BlockLivenessRange &block_range: problem.block_ranges())
        {
            if(block_range.block == nullptr ||
               block_range.range.start != expected_block_start ||
               block_range.range.empty())
            {
                fatal("invalid JIT allocator block liveness range");
            }
            size_t expected_size =
                (block_range.block->instructions().size() + 2) * 2;
            if(block_range.range.length() != expected_size ||
               !block_ranges.emplace(block_range.block, block_range.range)
                    .second)
            {
                fatal("incorrect JIT allocator block liveness range");
            }

            LivenessPosition entry_after = block_range.range.start.next();
            for(Instruction parameter: block_range.block->parameters())
            {
                if(!parameter_positions.emplace(parameter.id(), entry_after)
                        .second)
                {
                    fatal("duplicate JIT allocator block parameter");
                }
            }
            for(size_t index = 0;
                index < block_range.block->instructions().size(); ++index)
            {
                LivenessPosition early(block_range.range.start.value() + 2 +
                                       index * 2);
                Instruction instruction =
                    block_range.block->instruction_at(index);
                if(!instruction_positions
                        .emplace(instruction.id(),
                                 InstructionPosition{block_range.block, early,
                                                     early.next()})
                        .second)
                {
                    fatal("duplicate JIT allocator instruction");
                }
            }
            expected_block_start = block_range.range.end;
        }

        ProgramValueRangeMap program_value_ranges;
        for(const Occurrence &occurrence: problem.occurrences())
        {
            if(occurrence.anchor.kind() !=
               OccurrenceAnchor::Kind::InstructionResult)
            {
                continue;
            }
            if(occurrence.live_range.value() >= problem.live_ranges().size() ||
               !program_value_ranges
                    .emplace(occurrence.anchor.instruction_id(),
                             occurrence.live_range)
                    .second)
            {
                fatal("invalid JIT allocator result range mapping");
            }
        }

        for(size_t index = 0; index < problem.occurrences().size(); ++index)
        {
            const Occurrence &occurrence = problem.occurrences()[index];
            if(occurrence.live_range.value() >= problem.live_ranges().size())
            {
                fatal("JIT allocator occurrence names no live range");
            }
            const LiveRange &live_range =
                problem.live_ranges()[occurrence.live_range.value()];
            if(!live_range.range.contains(occurrence.minimum_coverage) ||
               !occurrence.minimum_coverage.contains(occurrence.position))
            {
                fatal("invalid JIT allocator occurrence");
            }

            switch(occurrence.anchor.kind())
            {
                case OccurrenceAnchor::Kind::InstructionResult:
                    {
                        InstructionId instruction =
                            occurrence.anchor.instruction_id();
                        LivenessPosition expected = LivenessPosition(0);
                        auto parameter = parameter_positions.find(instruction);
                        if(parameter != parameter_positions.end())
                        {
                            expected = parameter->second;
                            if(occurrence.minimum_coverage !=
                               LivenessRange{expected, expected.next()})
                            {
                                fatal("JIT allocator block parameter is not "
                                      "live at block entry");
                            }
                        }
                        else
                        {
                            auto position =
                                instruction_positions.find(instruction);
                            if(position == instruction_positions.end() ||
                               (occurrence.position != position->second.early &&
                                occurrence.position != position->second.late))
                            {
                                fatal("JIT allocator result anchor is outside "
                                      "the graph");
                            }
                            expected = occurrence.position;
                            AccessTiming timing =
                                expected == position->second.early
                                    ? AccessTiming::Early
                                    : AccessTiming::Late;
                            if(occurrence.minimum_coverage !=
                               minimum_liveness_coverage(position->second.early,
                                                         occurrence.kind,
                                                         timing))
                            {
                                fatal("JIT allocator result has insufficient "
                                      "liveness coverage");
                            }
                        }
                        Instruction definition =
                            live_range.block->storage()->instruction(
                                instruction);
                        ResultDefinitionKind definition_kind =
                            instruction_kind_metadata(definition.kind())
                                .result_definition_kind;
                        bool valid_definition =
                            definition_kind == ResultDefinitionKind::Def
                                ? occurrence.kind == OccurrenceKind::Def &&
                                      live_range.origin.kind() ==
                                          LiveRangeOrigin::Kind::ProgramValue &&
                                      live_range.origin.instruction_id() ==
                                          instruction
                                : definition_kind ==
                                          ResultDefinitionKind::ForwardingDef &&
                                      occurrence.kind ==
                                          OccurrenceKind::ForwardingDef &&
                                      live_range.origin.kind() ==
                                          LiveRangeOrigin::Kind::ProgramValue &&
                                      forwarding_definition_matches_source(
                                          definition, occurrence.live_range,
                                          program_value_ranges);
                        if(!valid_definition || occurrence.position != expected)
                        {
                            fatal("invalid JIT allocator result occurrence");
                        }
                        break;
                    }
                case OccurrenceAnchor::Kind::InstructionOperand:
                    {
                        InstructionId instruction =
                            occurrence.anchor.instruction_id();
                        auto position = instruction_positions.find(instruction);
                        std::optional<InstructionId> definition =
                            instruction_operand_definition(
                                live_range.block->storage()->instruction(
                                    instruction),
                                occurrence.anchor.index());
                        auto definition_range =
                            definition.has_value()
                                ? program_value_ranges.find(*definition)
                                : program_value_ranges.end();
                        if(position == instruction_positions.end() ||
                           position->second.block != live_range.block ||
                           (occurrence.position != position->second.early &&
                            occurrence.position != position->second.late) ||
                           occurrence.kind != OccurrenceKind::Use ||
                           live_range.origin.kind() !=
                               LiveRangeOrigin::Kind::ProgramValue ||
                           definition_range == program_value_ranges.end() ||
                           definition_range->second != occurrence.live_range)
                        {
                            fatal("invalid JIT allocator operand occurrence");
                        }
                        AccessTiming timing =
                            occurrence.position == position->second.early
                                ? AccessTiming::Early
                                : AccessTiming::Late;
                        if(occurrence.minimum_coverage !=
                           minimum_liveness_coverage(position->second.early,
                                                     OccurrenceKind::Use,
                                                     timing))
                        {
                            fatal("JIT allocator operand has insufficient "
                                  "liveness coverage");
                        }
                        break;
                    }
                case OccurrenceAnchor::Kind::BlockEdgeArgument:
                    {
                        const BlockEdge *edge = occurrence.anchor.block_edge();
                        size_t argument_index = occurrence.anchor.index();
                        auto range = block_ranges.find(live_range.block);
                        auto definition_range =
                            edge != nullptr &&
                                    argument_index < edge->arguments().size()
                                ? program_value_ranges.find(
                                      edge->arguments()[argument_index]
                                          .instruction_id())
                                : program_value_ranges.end();
                        if(edge == nullptr ||
                           edge->source() != live_range.block ||
                           argument_index >= edge->arguments().size() ||
                           range == block_ranges.end() ||
                           occurrence.position.value() + 2 !=
                               range->second.end.value() ||
                           occurrence.kind != OccurrenceKind::Use ||
                           live_range.origin.kind() !=
                               LiveRangeOrigin::Kind::ProgramValue ||
                           definition_range == program_value_ranges.end() ||
                           definition_range->second != occurrence.live_range ||
                           occurrence.minimum_coverage !=
                               LivenessRange{occurrence.position,
                                             occurrence.position.next()})
                        {
                            fatal("invalid JIT allocator edge occurrence");
                        }
                        break;
                    }
                case OccurrenceAnchor::Kind::InstructionTemporary:
                    {
                        InstructionId instruction =
                            occurrence.anchor.instruction_id();
                        auto position = instruction_positions.find(instruction);
                        if(position == instruction_positions.end() ||
                           position->second.block != live_range.block ||
                           occurrence.kind != OccurrenceKind::Temporary ||
                           occurrence.position != position->second.early ||
                           live_range.origin.kind() !=
                               LiveRangeOrigin::Kind::Temporary ||
                           live_range.origin.instruction_id() != instruction ||
                           live_range.origin.temporary_index() !=
                               occurrence.anchor.index() ||
                           occurrence.minimum_coverage !=
                               LivenessRange{position->second.early,
                                             position->second.late.next()} ||
                           live_range.range.start != position->second.early ||
                           live_range.range.end != position->second.late.next())
                        {
                            fatal("invalid JIT allocator temporary occurrence");
                        }
                        break;
                    }
            }
        }

        std::vector<bool> bundled(problem.live_ranges().size(), false);
        for(size_t index = 0; index < problem.live_ranges().size(); ++index)
        {
            LiveRangeId live_range_id(index);
            const LiveRange &live_range = problem.live_ranges()[index];
            auto block_range = block_ranges.find(live_range.block);
            if(block_range == block_ranges.end() ||
               !block_range->second.contains(live_range.range) ||
               live_range.range.empty() || live_range.occurrences.empty())
            {
                fatal("invalid JIT allocator live range");
            }

            LivenessPosition previous = live_range.range.start;
            bool first = true;
            std::unordered_set<size_t> seen_occurrences;
            for(OccurrenceId occurrence_id: live_range.occurrences)
            {
                if(occurrence_id.value() >= problem.occurrences().size() ||
                   !seen_occurrences.insert(occurrence_id.value()).second)
                {
                    fatal("JIT allocator live range names no occurrence");
                }
                const Occurrence &occurrence =
                    problem.occurrences()[occurrence_id.value()];
                if(occurrence.live_range != live_range_id ||
                   (!first && occurrence.position < previous))
                {
                    fatal("JIT allocator live-range occurrences are malformed");
                }
                previous = occurrence.position;
                first = false;
            }

            LivenessPosition previous_fixed = live_range.range.start;
            first = true;
            std::unordered_set<size_t> seen_fixed;
            for(FixedConstraintId fixed_id: live_range.fixed_constraints)
            {
                if(fixed_id.value() >= problem.fixed_constraints().size() ||
                   !seen_fixed.insert(fixed_id.value()).second)
                {
                    fatal("JIT allocator live range names no fixed constraint");
                }
                const FixedLocationConstraint &fixed =
                    problem.fixed_constraints()[fixed_id.value()];
                if(fixed.live_range != live_range_id ||
                   (!first && fixed.position < previous_fixed))
                {
                    fatal("JIT allocator fixed constraints are malformed");
                }
                previous_fixed = fixed.position;
                first = false;
            }
        }

        for(const FixedOperandCopyConstraint &fixed_operand_copy:
            problem.fixed_operand_copies())
        {
            if(fixed_operand_copy.source.value() >=
               problem.occurrences().size())
            {
                fatal("JIT fixed operand copy names no occurrence");
            }
            const Occurrence &source =
                problem.occurrences()[fixed_operand_copy.source.value()];
            if(source.kind != OccurrenceKind::Use ||
               source.anchor.kind() !=
                   OccurrenceAnchor::Kind::InstructionOperand ||
               source.register_required ||
               fixed_operand_copy.destination.register_class() !=
                   problem.live_ranges()[source.live_range.value()]
                       .register_class)
            {
                fatal("invalid JIT fixed operand copy");
            }
        }

        for(const LiveBundle &bundle: problem.bundles())
        {
            if(bundle.fragments.empty())
            {
                fatal("initial JIT allocator bundle is empty");
            }
            std::vector<FixedConstraintId> expected_fixed;
            for(const BundleFragment &fragment: bundle.fragments)
            {
                if(fragment.source.value() >= problem.live_ranges().size() ||
                   bundled[fragment.source.value()])
                {
                    fatal("JIT allocator bundle has invalid source ownership");
                }
                bundled[fragment.source.value()] = true;
                const LiveRange &source =
                    problem.live_ranges()[fragment.source.value()];
                if(fragment.range != source.range ||
                   bundle.register_class != source.register_class)
                {
                    fatal("invalid initial JIT allocator bundle");
                }
                expected_fixed.insert(expected_fixed.end(),
                                      source.fixed_constraints.begin(),
                                      source.fixed_constraints.end());
            }
            for(size_t index = 1; index < bundle.fragments.size(); ++index)
            {
                if(bundle.fragments[index - 1].range.end >
                   bundle.fragments[index].range.start)
                {
                    fatal("initial JIT allocator bundle overlaps itself");
                }
            }
            std::ranges::sort(expected_fixed, [&](FixedConstraintId lhs,
                                                  FixedConstraintId rhs) {
                LivenessPosition lhs_position =
                    problem.fixed_constraints()[lhs.value()].position;
                LivenessPosition rhs_position =
                    problem.fixed_constraints()[rhs.value()].position;
                return lhs_position != rhs_position
                           ? lhs_position < rhs_position
                           : lhs < rhs;
            });
            if(bundle.fixed_constraints != expected_fixed)
            {
                fatal("initial JIT allocator bundle loses fixed constraints");
            }
        }
        if(std::ranges::find(bundled, false) != bundled.end())
        {
            fatal("initial JIT allocator bundles do not cover every range");
        }

        for(size_t index = 0; index < problem.fixed_constraints().size();
            ++index)
        {
            const FixedLocationConstraint &fixed =
                problem.fixed_constraints()[index];
            if(fixed.live_range.value() >= problem.live_ranges().size() ||
               fixed.occurrence.value() >= problem.occurrences().size())
            {
                fatal("invalid JIT allocator fixed constraint");
            }
            const Occurrence &occurrence =
                problem.occurrences()[fixed.occurrence.value()];
            if(occurrence.live_range != fixed.live_range ||
               occurrence.position != fixed.position ||
               !occurrence_is_fixed(
                   problem.live_ranges()[fixed.live_range.value()],
                   fixed.occurrence, problem.fixed_constraints()))
            {
                fatal("JIT allocator fixed constraint does not match its "
                      "occurrence");
            }
        }

        for(const ClobberReservation &clobber: problem.clobbers())
        {
            auto position = instruction_positions.find(clobber.instruction);
            if(position == instruction_positions.end() ||
               clobber.range.start != position->second.late ||
               clobber.range.end != position->second.late.next())
            {
                fatal("invalid JIT allocator clobber reservation");
            }
        }

        for(const BundleAffinity &affinity: problem.bundle_affinities())
        {
            if(affinity.source.value() >= problem.occurrences().size() ||
               affinity.destination.value() >= problem.occurrences().size())
            {
                fatal("invalid JIT allocator bundle affinity");
            }
            const Occurrence &source =
                problem.occurrences()[affinity.source.value()];
            const Occurrence &destination =
                problem.occurrences()[affinity.destination.value()];
            switch(affinity.kind)
            {
                case BundleAffinityKind::BlockEdge:
                    if(affinity.edge == nullptr ||
                       affinity.argument_index >=
                           affinity.edge->arguments().size() ||
                       affinity.argument_index >=
                           affinity.edge->target()->parameters().size() ||
                       source.anchor.kind() !=
                           OccurrenceAnchor::Kind::BlockEdgeArgument ||
                       source.anchor.block_edge() != affinity.edge ||
                       source.anchor.index() != affinity.argument_index ||
                       destination.anchor.kind() !=
                           OccurrenceAnchor::Kind::InstructionResult ||
                       destination.anchor.instruction_id() !=
                           affinity.edge->target()
                               ->parameter_at(affinity.argument_index)
                               .id())
                    {
                        fatal(
                            "JIT allocator block-edge affinity mismatches its "
                            "CFG edge");
                    }
                    break;
                case BundleAffinityKind::SameAsInput:
                    if(affinity.edge != nullptr ||
                       affinity.argument_index != 0 ||
                       source.anchor.kind() !=
                           OccurrenceAnchor::Kind::InstructionOperand ||
                       destination.anchor.kind() !=
                           OccurrenceAnchor::Kind::InstructionResult ||
                       source.anchor.instruction_id() !=
                           destination.anchor.instruction_id())
                    {
                        fatal("JIT allocator same-as-input affinity mismatches "
                              "its instruction");
                    }
                    break;
            }
        }
    }

    void verify_bundle_assignments(const PreparedAllocationProblem &problem,
                                   const AllocationConstraints &constraints,
                                   std::span<const LiveBundle> bundles,
                                   const BundleLocationAssignments &assignments)
    {
        if(assignments.size() != bundles.size())
        {
            fatal("JIT allocator assignment count does not match bundles");
        }

        auto ranges_overlap = [](LivenessRange lhs, LivenessRange rhs) {
            return lhs.start < rhs.end && rhs.start < lhs.end;
        };
        std::vector<bool> fixed_operand_copy_occurrences(
            problem.occurrences().size(), false);
        for(const FixedOperandCopyConstraint &copy:
            problem.fixed_operand_copies())
        {
            fixed_operand_copy_occurrences[copy.source.value()] = true;
        }
        auto is_fixed_operand_copy = [&](OccurrenceId occurrence) {
            return fixed_operand_copy_occurrences[occurrence.value()];
        };

        for(size_t bundle_index = 0; bundle_index < bundles.size();
            ++bundle_index)
        {
            BundleId bundle_id(bundle_index);
            const LiveBundle &bundle = bundles[bundle_index];
            ProgramLocation location = assignments.location_for(bundle_id);
            if(location.is_register())
            {
                PhysicalRegister reg = location.reg();
                const RegisterClassDefinition &definition =
                    constraints.register_class(bundle.register_class);
                if(reg.register_class() != bundle.register_class ||
                   !definition.members().contains(reg))
                {
                    fatal("JIT allocator bundle assigned an incompatible "
                          "register");
                }
            }

            for(FixedConstraintId fixed_id: bundle.fixed_constraints)
            {
                PhysicalLocation fixed =
                    problem.fixed_constraints()[fixed_id.value()].location;
                if(!location.is_physical() ||
                   !fixed.aliases(location.physical()))
                {
                    fatal("JIT allocator assignment violates fixed constraint");
                }
            }

            for(const BundleFragment &fragment: bundle.fragments)
            {
                if(location.is_register())
                {
                    for(const ClobberReservation &clobber: problem.clobbers())
                    {
                        if(clobber.reg == location.reg() &&
                           ranges_overlap(fragment.range, clobber.range))
                        {
                            fatal(
                                "JIT allocator assignment overlaps a clobber");
                        }
                    }
                }
                else if(location.is_stack())
                {
                    const LiveRange &source =
                        problem.live_ranges()[fragment.source.value()];
                    for(OccurrenceId occurrence_id: source.occurrences)
                    {
                        const Occurrence &occurrence =
                            problem.occurrences()[occurrence_id.value()];
                        if(fragment.range.contains(
                               occurrence.minimum_coverage) &&
                           occurrence.register_required &&
                           !occurrence_is_fixed(source, occurrence_id,
                                                problem.fixed_constraints()))
                        {
                            fatal("JIT stack bundle covers a register-only "
                                  "occurrence");
                        }
                    }
                }
                else
                {
                    assert(location.is_spill_slot());
                    const LiveRange &source =
                        problem.live_ranges()[fragment.source.value()];
                    for(OccurrenceId occurrence_id: source.occurrences)
                    {
                        const Occurrence &occurrence =
                            problem.occurrences()[occurrence_id.value()];
                        if(fragment.range.contains(
                               occurrence.minimum_coverage) &&
                           !is_fixed_operand_copy(occurrence_id))
                        {
                            fatal("JIT spill carrier contains an observable "
                                  "occurrence");
                        }
                    }
                }
            }

            for(size_t other_index = 0; other_index < bundle_index;
                ++other_index)
            {
                BundleId other_id(other_index);
                if(!assignments.location_for(other_id).aliases(location))
                {
                    continue;
                }
                const LiveBundle &other = bundles[other_index];
                if(bundles_overlap(bundle, other))
                {
                    fatal("JIT allocator assignments interfere");
                }
            }
        }
    }

    void verify_register_allocation(const PreparedAllocationProblem &problem,
                                    const AllocationConstraints &constraints,
                                    const RegisterAllocationResult &allocation)
    {
        std::span<const LiveBundle> bundles = allocation.bundles();
        if(allocation.fixed_operand_copies().size() !=
           problem.fixed_operand_copies().size())
        {
            fatal("JIT allocation loses fixed operand copies");
        }
        for(size_t index = 0; index < problem.fixed_operand_copies().size();
            ++index)
        {
            const FixedOperandCopyConstraint &expected =
                problem.fixed_operand_copies()[index];
            const FixedOperandCopyFixup &actual =
                allocation.fixed_operand_copies()[index];
            if(actual.source != expected.source ||
               actual.destination != expected.destination)
            {
                fatal("JIT allocation changes a fixed operand copy");
            }
        }
        std::vector<bool> used_spill_slots(allocation.spill_slot_count(),
                                           false);
        for(size_t index = 0; index < allocation.locations().size(); ++index)
        {
            ProgramLocation location =
                allocation.locations().location_for(BundleId(index));
            if(!location.is_spill_slot())
            {
                continue;
            }
            if(location.spill_slot().value() >= used_spill_slots.size())
            {
                fatal("JIT allocation names no spill slot");
            }
            used_spill_slots[location.spill_slot().value()] = true;
        }
        if(std::ranges::find(used_spill_slots, false) != used_spill_slots.end())
        {
            fatal("JIT allocation has an unused spill slot");
        }
        std::vector<std::vector<LivenessRange>> fragments_by_source(
            problem.live_ranges().size());
        for(const LiveBundle &bundle: bundles)
        {
            if(bundle.fragments.empty())
            {
                fatal("JIT allocation contains an empty bundle");
            }
            for(const BundleFragment &fragment: bundle.fragments)
            {
                if(fragment.source.value() >= problem.live_ranges().size() ||
                   fragment.range.empty() ||
                   !problem.live_ranges()[fragment.source.value()]
                        .range.contains(fragment.range))
                {
                    fatal("JIT allocation contains an invalid fragment");
                }
                fragments_by_source[fragment.source.value()].push_back(
                    fragment.range);
            }
        }

        for(size_t source_index = 0;
            source_index < problem.live_ranges().size(); ++source_index)
        {
            std::vector<LivenessRange> &fragments =
                fragments_by_source[source_index];
            std::ranges::sort(fragments,
                              [](LivenessRange lhs, LivenessRange rhs) {
                                  return lhs.start < rhs.start;
                              });
            LivenessPosition expected =
                problem.live_ranges()[source_index].range.start;
            for(LivenessRange fragment: fragments)
            {
                if(fragment.start != expected)
                {
                    fatal("JIT bundle partition loses or overlaps liveness");
                }
                expected = fragment.end;
            }
            if(expected != problem.live_ranges()[source_index].range.end)
            {
                fatal("JIT bundle partition does not cover a live range");
            }
        }

        for(const BundleTransferSet &set: allocation.transfers().sets())
        {
            bool valid_point = false;
            switch(set.point.kind())
            {
                case TransferPoint::Kind::BeforeInstruction:
                    valid_point = true;
                    break;
                case TransferPoint::Kind::BlockEntry:
                case TransferPoint::Kind::BlockExit:
                    valid_point = set.point.block() != nullptr;
                    break;
                case TransferPoint::Kind::BlockEdge:
                    valid_point = set.point.edge() != nullptr;
                    break;
            }
            if(!valid_point || set.transfers.empty())
            {
                fatal("invalid JIT bundle transfer set");
            }
            for(const BundleTransfer &transfer: set.transfers)
            {
                if(transfer.source.value() >= bundles.size() ||
                   transfer.destination.value() >= bundles.size() ||
                   transfer.source == transfer.destination)
                {
                    fatal("invalid JIT bundle transfer");
                }
                bool connected = false;
                if(set.point.kind() == TransferPoint::Kind::BlockEdge)
                {
                    for(const BundleAffinity &affinity:
                        problem.bundle_affinities())
                    {
                        if(affinity.kind == BundleAffinityKind::BlockEdge &&
                           affinity.edge == set.point.edge() &&
                           bundle_covers_occurrence(
                               bundles[transfer.source.value()], problem,
                               affinity.source) &&
                           bundle_covers_occurrence(
                               bundles[transfer.destination.value()], problem,
                               affinity.destination))
                        {
                            connected = true;
                        }
                    }
                }
                else
                {
                    for(const BundleFragment &source:
                        bundles[transfer.source.value()].fragments)
                    {
                        for(const BundleFragment &destination:
                            bundles[transfer.destination.value()].fragments)
                        {
                            if(source.source == destination.source &&
                               source.range.end == destination.range.start)
                            {
                                connected = true;
                            }
                        }
                    }
                }
                if(!connected)
                {
                    fatal("JIT bundle transfer connects no adjacent fragments");
                }
            }
        }

        verify_bundle_assignments(problem, constraints, bundles,
                                  allocation.locations());
    }

    namespace
    {
        // Unlike physical aliasing, publication must preserve the stack kind.
        bool same_location(PhysicalLocation actual, PhysicalLocation expected)
        {
            return actual == expected &&
                   (!actual.is_stack() ||
                    actual.stack().kind() == expected.stack().kind());
        }

        std::vector<PhysicalLocation>
        expected_bundle_locations(const ControlFlowGraph &graph,
                                  const RegisterAllocationResult &allocation)
        {
            uint32_t extent = 0;
            if(allocation.spill_slot_count() != 0)
            {
                if(!graph.bytecode_state_order())
                {
                    fatal("JIT published spills require frame metadata");
                }
                const auto &order = *graph.bytecode_state_order();
                extent = round_up_to_abi_alignment(order.n_locals() +
                                                   order.n_temporaries());
            }
            std::vector<PhysicalLocation> locations;
            locations.reserve(allocation.bundles().size());
            for(size_t i = 0; i < allocation.bundles().size(); ++i)
            {
                auto location =
                    allocation.locations().location_for(BundleId(i));
                if(location.is_physical())
                {
                    locations.push_back(location.physical());
                    continue;
                }
                int32_t offset =
                    -int32_t(extent + 1 + location.spill_slot().value());
                locations.push_back(PhysicalLocation::stack(
                    {StackLocationKind::SpillSlot, offset}));
            }
            return locations;
        }

        // Walk from fragments to their uses, independently of publication's
        // binary search from an occurrence to the covering bundle.
        std::vector<std::optional<PhysicalLocation>>
        expected_carriers(const PreparedAllocationProblem &problem,
                          std::span<const LiveBundle> bundles,
                          std::span<const PhysicalLocation> locations)
        {
            std::vector<std::optional<PhysicalLocation>> carriers(
                problem.occurrences().size());
            for(size_t i = 0; i < bundles.size(); ++i)
            {
                for(const auto &fragment: bundles[i].fragments)
                {
                    const auto &range =
                        problem.live_ranges()[fragment.source.value()];
                    for(auto id: range.occurrences)
                    {
                        if(!fragment.range.contains(
                               problem.occurrences()[id.value()]
                                   .minimum_coverage))
                        {
                            continue;
                        }
                        if(carriers[id.value()])
                        {
                            fatal("JIT occurrence has multiple covering "
                                  "fragments");
                        }
                        carriers[id.value()] = locations[i];
                    }
                }
            }
            if(std::ranges::any_of(
                   carriers, [](const auto &carrier) { return !carrier; }))
            {
                fatal("JIT occurrence has no covering fragment");
            }
            return carriers;
        }

        void verify_published_occurrences(
            const ControlFlowGraph &graph,
            const PreparedAllocationProblem &problem,
            const AllocationConstraints &constraints,
            const OccurrenceAssignments &assignments,
            std::span<const std::optional<PhysicalLocation>> carriers)
        {
            struct ExpectedFixedCopy
            {
                PhysicalRegister destination;
                bool requested = false;
            };
            absl::flat_hash_map<std::pair<InstructionId, size_t>,
                                ExpectedFixedCopy>
                fixed;
            for(const auto &instruction: constraints.instruction_overrides())
            {
                for(const auto &input: instruction.input_overrides())
                {
                    if(input.requirement.kind() ==
                       LocationRequirement::Kind::FixedOperandCopy)
                    {
                        fixed.emplace(std::pair{instruction.instruction_id(),
                                                input.operand_index},
                                      ExpectedFixedCopy{
                                          input.requirement
                                              .fixed_operand_copy_register()});
                    }
                }
            }
            // Effective input lookup alone cannot detect a missing identity
            // copy. Only composition may discard a requested copy.
            for(const auto &request: problem.fixed_operand_copies())
            {
                const auto &anchor =
                    problem.occurrences()[request.source.value()].anchor;
                auto copy =
                    fixed.find({anchor.instruction_id(), anchor.index()});
                if(copy == fixed.end())
                {
                    fatal("unexpected JIT fixed operand copy request");
                }
                if(copy->second.requested)
                {
                    fatal("duplicate JIT fixed operand copy request");
                }
                if(copy->second.destination != request.destination)
                {
                    fatal("incorrect JIT fixed operand copy destination");
                }
                copy->second.requested = true;
            }
            for(size_t i = 0; i < carriers.size(); ++i)
            {
                const auto &anchor = problem.occurrences()[i].anchor;
                auto expected = *carriers[i];
                switch(anchor.kind())
                {
                    case OccurrenceAnchor::Kind::InstructionResult:
                        if(!same_location(
                               assignments.result(anchor.instruction_id()),
                               expected))
                        {
                            fatal("incorrect published JIT result location");
                        }
                        break;
                    case OccurrenceAnchor::Kind::InstructionTemporary:
                        if(!same_location(
                               assignments.temporary(anchor.instruction_id(),
                                                     anchor.index()),
                               expected))
                        {
                            fatal("incorrect published JIT temporary location");
                        }
                        break;
                    case OccurrenceAnchor::Kind::InstructionOperand:
                        {
                            auto instruction = graph.storage()->instruction(
                                anchor.instruction_id());
                            auto copy =
                                fixed.find({instruction.id(), anchor.index()});
                            if(copy != fixed.end())
                            {
                                if(!copy->second.requested)
                                {
                                    fatal("missing JIT fixed operand copy "
                                          "request");
                                }
                                expected = PhysicalLocation::reg(
                                    copy->second.destination);
                                fixed.erase(copy);
                            }
                            if(!same_location(assignments.input(instruction,
                                                                anchor.index()),
                                              expected))
                            {
                                fatal("incorrect published JIT input location");
                            }
                            break;
                        }
                    case OccurrenceAnchor::Kind::BlockEdgeArgument:
                        break;
                }
            }
            if(!fixed.empty())
            {
                fatal("JIT fixed operand copy has no input occurrence");
            }
        }

        void verify_transfer_registers(ParallelTransfer phase,
                                       const AllocationConstraints &constraints)
        {
            for(const Transfer &transfer: phase)
            {
                const RegisterClass cls = register_class(transfer.type);
                for(auto location: {transfer.source, transfer.destination})
                {
                    if(location.is_stack())
                    {
                        continue;
                    }
                    auto reg = location.reg();
                    if(reg.register_class() != cls)
                    {
                        fatal("JIT transfer register class mismatch");
                    }
                    auto scratch = constraints.register_class(cls).scratch();
                    if(reg == scratch.saved || reg == scratch.temporary)
                    {
                        fatal("JIT transfer uses a reserved scratch register");
                    }
                }
            }
        }

        // A slot has one class until the next original instruction, even
        // when composition would eliminate one of the reads or writes.
        void verify_slot_classes(const TransferSequence &first,
                                 const TransferSequence &second)
        {
            absl::flat_hash_map<int32_t, RegisterClass> classes;
            auto check = [&](PhysicalLocation location, RegisterClass cls) {
                if(location.is_stack())
                {
                    auto [it, inserted] =
                        classes.emplace(location.stack().frame_offset(), cls);
                    if(!inserted && it->second != cls)
                    {
                        fatal("JIT stack slot changes class within a transfer "
                              "sequence");
                    }
                }
            };
            for(const auto *sequence: {&first, &second})
            {
                for(ParallelTransfer phase: *sequence)
                {
                    for(const Transfer &transfer: phase)
                    {
                        check(transfer.source, register_class(transfer.type));
                        check(transfer.destination,
                              register_class(transfer.type));
                    }
                }
            }
        }

        struct ExpectedTransfers
        {
            std::vector<Transfer> regular;
            std::vector<Transfer> fixed;
        };

        void verify_phase(ParallelTransfer expected,
                          const TransferSequence &actual, size_t &index)
        {
            if(expected.empty())
            {
                return;
            }
            if(index >= actual.size() ||
               !std::ranges::equal(
                   expected, actual[index],
                   [](const Transfer &a, const Transfer &b) {
                       return a.type == b.type &&
                              same_location(a.source, b.source) &&
                              same_location(a.destination, b.destination);
                   }))
            {
                fatal("incorrect published JIT transfer phase");
            }
            ++index;
        }
    }  // namespace

    void verify_transfer_sequence(const TransferSequence &first,
                                  const TransferSequence &second)
    {
        struct Binding
        {
            Storage key;
            AllocationType type;
            size_t last_write = 0;
        };

        // Keep every accessed extent, even after its value is overwritten.
        absl::InlinedVector<Binding, 4> bindings;
        auto bind = [&](Storage key, AllocationType type) -> Binding & {
            for(Binding &binding: bindings)
            {
                if(binding.key == key)
                    return binding;
                if(interferes(binding.key, key))
                    fatal("overlapping JIT transfer extents");
            }
            return bindings.emplace_back(Binding{key, type});
        };

        size_t phase_id = 0;
        for(const TransferSequence *part: {&first, &second})
        {
            for(ParallelTransfer phase: *part)
            {
                ++phase_id;
                // The first read infers the incoming type. All other reads
                // in this phase must still see the pre-write type.
                for(const Transfer &transfer: phase)
                {
                    const Storage src = storage(transfer.type, transfer.source);
                    if(bind(src, transfer.type).type != transfer.type)
                        fatal("inconsistent JIT transfer read type");
                }
                for(const Transfer &transfer: phase)
                {
                    const Storage dst =
                        storage(transfer.type, transfer.destination);
                    Binding &binding = bind(dst, transfer.type);
                    if(binding.last_write == phase_id)
                        fatal("duplicate JIT transfer destination in parallel "
                              "phase");
                    binding.last_write = phase_id;
                    binding.type = transfer.type;
                }
            }
        }
    }

    void verify_published_allocation(const ControlFlowGraph &graph,
                                     const PreparedAllocationProblem &problem,
                                     const RegisterAllocationResult &allocation,
                                     const AllocationConstraints &constraints,
                                     const PublishedAllocation &published)
    {
        if(published.managed_frame_spill_extent() !=
           allocation.spill_slot_count())
        {
            fatal("incorrect published JIT spill extent");
        }
        auto locations = expected_bundle_locations(graph, allocation);
        auto carriers =
            expected_carriers(problem, allocation.bundles(), locations);
        verify_published_occurrences(graph, problem, constraints,
                                     published.assignments(), carriers);

        absl::flat_hash_map<TransferPoint, ExpectedTransfers> pending;
        for(const auto &set: allocation.transfers().sets())
        {
            for(const auto &transfer: set.transfers)
            {
                auto cls = allocation.bundles()[transfer.destination.value()]
                               .register_class;
                pending[set.point].regular.push_back(
                    {allocation_type_64(cls),
                     locations[transfer.source.value()],
                     locations[transfer.destination.value()]});
            }
        }
        for(const auto &copy: problem.fixed_operand_copies())
        {
            const auto &anchor =
                problem.occurrences()[copy.source.value()].anchor;
            auto point =
                TransferPoint::before_instruction(anchor.instruction_id());
            pending[point].fixed.push_back(
                {allocation_type_64(copy.destination.register_class()),
                 *carriers[copy.source.value()],
                 PhysicalLocation::reg(copy.destination)});
        }

        const auto &schedule = published.transfers();
        size_t visited = 0;
        auto check = [&](TransferPoint point, const TransferSequence &actual) {
            auto it = pending.find(point);
            size_t index = 0;
            if(it != pending.end())
            {
                verify_phase(it->second.regular, actual, index);
                verify_phase(it->second.fixed, actual, index);
                pending.erase(it);
                ++visited;
            }
            if(index != actual.size())
            {
                fatal("unexpected published JIT transfer phase");
            }
            for(ParallelTransfer phase: actual)
            {
                verify_transfer_registers(phase, constraints);
            }
        };
        for(const Block *block: graph.blocks())
        {
            auto entry = schedule.entry(block);
            check(TransferPoint::block_entry(block), entry);
            for(InstructionId id: block->instruction_ids())
            {
                auto before = schedule.before(id);
                check(TransferPoint::before_instruction(id), before);
                verify_transfer_sequence(entry, before);
                verify_slot_classes(entry, before);
                entry.clear();
            }
            if(block->block_successor_edges().size() != 0)
            {
                auto exit = schedule.exit(block);
                check(TransferPoint::block_exit(block), exit);
                for(const BlockEdge *edge: block->block_successor_edges())
                {
                    auto moves = schedule.edge(edge);
                    check(TransferPoint::block_edge(edge), moves);
                    verify_transfer_sequence(exit, moves);
                    verify_slot_classes(exit, moves);
                }
            }
        }
        if(!pending.empty() || visited != schedule.point_count())
        {
            fatal("orphaned JIT transfer point");
        }
    }
}  // namespace cl::jit
