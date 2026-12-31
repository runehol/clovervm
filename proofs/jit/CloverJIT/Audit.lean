import CloverJIT.AllocationDifferential.AssignmentKey
import CloverJIT.AllocationDifferential.Search
import CloverJIT.AllocationDifferential.Cost
import CloverJIT.AllocationDifferential.BundleOrder
import CloverJIT.AllocationDifferential.FrameLayout
import CloverJIT.AllocationDifferential.Requirements
import CloverJIT.AllocationDifferential.Target
import CloverJIT.Allocation.EdgeDestinations
import CloverJIT.Allocation.SplitDestinations
import CloverJIT.Allocation.OriginKeys
import CloverJIT.Allocation.StorageCompatibility
import CloverJIT.Allocation.PublishedSequences
import CloverJIT.Allocation.SplitOrigins
import CloverJIT.Allocation.EdgeOrigins
import CloverJIT.Allocation.EdgeValues
import CloverJIT.Allocation.EdgeTyping
import CloverJIT.Allocation.IncomingTyping
import CloverJIT.Allocation.ValidSequences
import CloverJIT.Allocation.BlockPlacement
import CloverJIT.Allocation.SplitPlacement
import CloverJIT.Allocation.EdgePlacement
import CloverJIT.Allocation.Materialization
import CloverJIT.Allocation.MaterializedAgreement
import CloverJIT.Allocation.EntryOrigins
import CloverJIT.Allocation.EntryAgreement
import CloverJIT.Allocation.DefinitionWrites
import CloverJIT.Allocation.Provenance
import CloverJIT.Allocation.Correctness
import CloverJIT.Allocation.SplitAgreement
import CloverJIT.Allocation.Definitions
import CloverJIT.Allocation.DefinitionAgreement
import CloverJIT.Allocation.UseAgreement
import CloverJIT.Allocation.FrameLayout
import CloverJIT.Allocation.PublicationProofs
import CloverJIT.Allocation.Completion
import CloverJIT.Allocation.ValueFlow
import CloverJIT.Allocation.RunSuppliers
import CloverJIT.Allocation.RegisterProgress
import CloverJIT.Allocation.Progress
import CloverJIT.Allocation.Ownership
import CloverJIT.Allocation.Loop
import CloverJIT.Allocation.Termination
import CloverJIT.Allocation.IndexBoundProofs
import CloverJIT.Allocation.ReferenceStrategyProofs
import CloverJIT.Allocation.LegalPlacements
import CloverJIT.Allocation.Successors
import CloverJIT.Allocation.StrategyProofs
import CloverJIT.Allocation.PlaceProofs
import CloverJIT.Allocation.LegalCuts
import CloverJIT.Allocation.SplittabilityProofs
import CloverJIT.Allocation.SplitProofs
import CloverJIT.Allocation.ValidityProofs
import CloverJIT.Allocation.AssignmentProofs
import CloverJIT.Allocation.PackingProofs
import CloverJIT.Allocation.FeasibilityProofs
import CloverJIT.Allocation.ProblemProofs
import CloverJIT.AssemblyProofs

/- Guard the exact transitive axiom dependencies of the public claims.
   AssemblyProofs imports the block and verifier proof chains. The JSON
   adapters and executable examples are outside this audit.

   Classical.choice enters through optimalRequirements (deciding an existential
   over program storage), List.perm_iff_count in the write check, and
   Classical.not_forall in helper prediction. Keep these guards separate
   from the lowering and CFG soundness claims. -/

/- Execution, inference and refinement -/

/-- info: 'CloverJIT.execute_eq_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.execute_eq_origin

/-- info: 'CloverJIT.inferTypes_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.inferTypes_correct

/-- info: 'CloverJIT.inferTypes_minimum' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.inferTypes_minimum

/-- info: 'CloverJIT.inferTypes_isSome_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.inferTypes_isSome_iff

/-- info: 'CloverJIT.inferTypes_none_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.inferTypes_none_iff

/-- info: 'CloverJIT.Refines.values' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Refines.values

/-- info: 'CloverJIT.Refines.types' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Refines.types

/-- info: 'CloverJIT.Refines.trans' does not depend on any axioms -/
#guard_msgs in
#print axioms CloverJIT.Refines.trans

/-- info: 'CloverJIT.Refines.prepend' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Refines.prepend

/-- info: 'CloverJIT.Refines.continue' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Refines.«continue»

/-- info: 'CloverJIT.Refines.append' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Refines.append

/-- info: 'CloverJIT.Refines.scratchIndependent' does not depend on any axioms -/
#guard_msgs in
#print axioms CloverJIT.Refines.scratchIndependent

/-- info: 'CloverJIT.TypeConsistent.scratchIndependent' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.TypeConsistent.scratchIndependent

/-- info: 'CloverJIT.Refines.locations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Refines.locations

/-- info: 'CloverJIT.Refines.compatible' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Refines.compatible

/- Sparse execution and ordinary verification -/

/-- info: 'CloverJIT.Origins.execute_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Origins.execute_correct

/-- info: 'CloverJIT.SparseState.summarize_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.SparseState.summarize_correct

/-- info: 'CloverJIT.checkReads_eq_some' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.checkReads_eq_some

/-- info: 'CloverJIT.verifyRefinement_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.verifyRefinement_correct

/- Composition -/

/-- info: 'CloverJIT.distinctDestinations_nodup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.distinctDestinations_nodup

/-- info: 'CloverJIT.composedAssignments_destinations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.composedAssignments_destinations

/-- info: 'CloverJIT.composedAssignments_noIdentity' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.composedAssignments_noIdentity

/-- info: 'CloverJIT.composed_miss' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.composed_miss

/-- info: 'CloverJIT.compose_effect' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.compose_effect

/-- info: 'CloverJIT.compose_refines' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.compose_refines

/-- info: 'CloverJIT.mem_compose_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.mem_compose_iff

/-- info: 'CloverJIT.compose_optimal' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.compose_optimal

/-- info: 'CloverJIT.NormalizedTransfer.requirements_eq' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.NormalizedTransfer.requirements_eq

/-- info: 'CloverJIT.compose_requirements' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.compose_requirements

/- Selection, cycle breaking and resolution -/

/-- info: 'CloverJIT.select_spec' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.select_spec

/-- info: 'CloverJIT.select_blocked' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.select_blocked

/-- info: 'CloverJIT.initializePending_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.initializePending_valid

/-- info: 'CloverJIT.ValidPending.cycles' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.ValidPending.cycles

/-- info: 'CloverJIT.ValidPending.saved_free' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.ValidPending.saved_free

/-- info: 'CloverJIT.remaining_readiness' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.remaining_readiness

/-- info: 'CloverJIT.step_length' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.step_length

/-- info: 'CloverJIT.step_preserves_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.step_preserves_valid

/-- info: 'CloverJIT.step_refines' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.step_refines

/-- info: 'CloverJIT.resolvePending_refines' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.resolvePending_refines

/-- info: 'CloverJIT.resolve_refines' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.resolve_refines

/-- info: 'CloverJIT.resolve_writes' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.resolve_writes

/-- info: 'CloverJIT.resolve_countWrites' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.resolve_countWrites

/- Sequence lowering and partitioning -/

/-- info: 'CloverJIT.correct_optimal_empty_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.correct_optimal_empty_iff

/-- info: 'CloverJIT.lowerSequence_refines' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_refines

/-- info: 'CloverJIT.lowerSequence_optimal' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_optimal

/-- info: 'CloverJIT.lowerSequence_empty_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_empty_iff

/-- info: 'CloverJIT.lowerSequence_locations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_locations

/-- info: 'CloverJIT.lowerSequence_scratchIndependent' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_scratchIndependent

/-- info: 'CloverJIT.lowerSequence_writes' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_writes

/-- info: 'CloverJIT.lowerParts_refines' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerParts_refines

/-- info: 'CloverJIT.joint_refines_parts' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.joint_refines_parts

/- Joint verification -/

/-- info: 'CloverJIT.correct_optimal_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.correct_optimal_iff

/-- info: 'CloverJIT.JointVerification.requiredInputs_minimum' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.JointVerification.requiredInputs_minimum

/-- info: 'CloverJIT.JointVerification.write_checks_iff' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.JointVerification.write_checks_iff

/-- info: 'CloverJIT.verifyJoint_correct' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.verifyJoint_correct

/-- info: 'CloverJIT.verifyJoint_lowerSequence' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.verifyJoint_lowerSequence

/-- info: 'CloverJIT.verifyJoint_empty_iff' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.verifyJoint_empty_iff

/- Scheduling and block refinement -/

/-- info: 'CloverJIT.schedule_coverage' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.schedule_coverage

/-- info: 'CloverJIT.validSchedule_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.validSchedule_iff

/-- info: 'CloverJIT.Terminator.atArm_map' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Terminator.atArm_map

/-- info: 'CloverJIT.Block.atPosition_map' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Block.atPosition_map

/-- info: 'CloverJIT.Block.map_comp' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Block.map_comp

/-- info: 'CloverJIT.Block.Refines.trans' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Block.Refines.trans

/-- info: 'CloverJIT.materialize_sound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.materialize_sound

/-- info: 'CloverJIT.Block.Refines.effects' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Block.Refines.effects

/-- info: 'CloverJIT.Block.Refines.types' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Block.Refines.types

/-- info: 'CloverJIT.Block.Refines.locations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Block.Refines.locations

/-- info: 'CloverJIT.materialize_effects' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.materialize_effects

/-- info: 'CloverJIT.materialize_preserves_originals' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.materialize_preserves_originals

/-- info: 'CloverJIT.materialize_preserves_terminator' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.materialize_preserves_terminator

/- Assembly, helper prediction and CFG refinement -/

/-- info: 'CloverJIT.original_presence' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.original_presence

/-- info: 'CloverJIT.original_structure' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.original_structure

/-- info: 'CloverJIT.helper_correspondence' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.helper_correspondence

/-- info: 'CloverJIT.arm_routing' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.arm_routing

/-- info: 'CloverJIT.followArm_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.followArm_correct

/-- info: 'CloverJIT.copiesAt_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.copiesAt_correct

/-- info: 'CloverJIT.transformCFG_sound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.transformCFG_sound

/-- info: 'CloverJIT.needsHelper_iff_sparse' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.needsHelper_iff_sparse

/-- info: 'CloverJIT.verifyJoint_needsHelper' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.verifyJoint_needsHelper

/-- info: 'CloverJIT.helper_prediction' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.helper_prediction

/-- info: 'CloverJIT.followArm_target' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.followArm_target

/-- info: 'CloverJIT.transformCFG_targets' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.transformCFG_targets

/- Allocation input and minimum coverage -/

/-- info: 'CloverJIT.Allocation.early_le' does not depend on any axioms -/
#guard_msgs in
#print axioms CloverJIT.Allocation.early_le

/-- info: 'CloverJIT.Allocation.lt_next' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.lt_next

/-- info: 'CloverJIT.Allocation.early_next' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.early_next

/-- info: 'CloverJIT.Allocation.Occurrence.minimumCoverage_cases' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Occurrence.minimumCoverage_cases

/-- info: 'CloverJIT.Allocation.Occurrence.minimumCoverage_contains' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Occurrence.minimumCoverage_contains

/-- info: 'CloverJIT.Allocation.Occurrence.minimumCoverage_nonempty' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Occurrence.minimumCoverage_nonempty

/-- info: 'CloverJIT.Allocation.Occurrence.minimumCoverage_inside' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Occurrence.minimumCoverage_inside

/-- info: 'CloverJIT.Allocation.Occurrence.overlap_same_instruction' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Occurrence.overlap_same_instruction

/-- info: 'CloverJIT.Allocation.WellFormedRange.decompose' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.WellFormedRange.decompose

/-- info: 'CloverJIT.Allocation.WellFormedRange.supplyingDefinition' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.WellFormedRange.supplyingDefinition

/-- info: 'CloverJIT.Allocation.WellFormedRange.coverage' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.WellFormedRange.coverage

/-- info: 'CloverJIT.Allocation.freshSlot_not_mem' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.freshSlot_not_mem

/- Backend feasibility and unblocked candidates -/

/-- info: 'CloverJIT.Allocation.exists_unblocked' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.exists_unblocked

/-- info: 'CloverJIT.Allocation.mem_demand' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.mem_demand

/-- info: 'CloverJIT.Allocation.available_nodup' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.available_nodup

/-- info: 'CloverJIT.Allocation.Feasible.exists_unblocked' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Feasible.exists_unblocked

/- Immutable packing -/

/-- info: 'CloverJIT.Allocation.PackingBundle.promote_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingBundle.promote_valid

/-- info: 'CloverJIT.Allocation.PackingBundle.merge_preserves' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingBundle.merge_preserves

/-- info: 'CloverJIT.Allocation.PackingBundle.merge_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingBundle.merge_iff

/-- info: 'CloverJIT.Allocation.initial_packing' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.initial_packing

/-- info: 'CloverJIT.Allocation.PackingInvariant.step' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingInvariant.step

/-- info: 'CloverJIT.Allocation.PackingInvariant.run' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingInvariant.run

/-- info: 'CloverJIT.Allocation.PackingBundle.finalize_entries' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingBundle.finalize_entries

/-- info: 'CloverJIT.Allocation.WellFormedBundle.nonempty' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.WellFormedBundle.nonempty

/-- info: 'CloverJIT.Allocation.PackingBundle.containsGroup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingBundle.containsGroup

/-- info: 'CloverJIT.Allocation.PackingInvariant.finalize' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingInvariant.finalize

/-- info: 'CloverJIT.Allocation.pack_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.pack_correct

/- Structural validity of the initial assignment -/

/-- info: 'CloverJIT.Allocation.WellFormedBundle.leadingDefinition' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.WellFormedBundle.leadingDefinition

/-- info: 'CloverJIT.Allocation.WellFormedBundle.orderedPositions' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.WellFormedBundle.orderedPositions

/-- info: 'CloverJIT.Allocation.Slice.whole_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.whole_valid

/-- info: 'CloverJIT.Allocation.ValidPartition.strictEndpoints' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.strictEndpoints

/-- info: 'CloverJIT.Allocation.Assignment.initial_partitioned' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.initial_partitioned

/-- info: 'CloverJIT.Allocation.Assignment.initial_unassigned' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.initial_unassigned

/- Physical coverage and assignment validity -/

/-- info: 'CloverJIT.Allocation.Assignment.initial_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.initial_valid

/-- info: 'CloverJIT.Allocation.ValidPartition.uniqueOwner' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.uniqueOwner

/-- info: 'CloverJIT.Allocation.ValidPartition.firstGroup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.firstGroup

/-- info: 'CloverJIT.Allocation.ValidPartition.origins' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.origins

/-- info: 'CloverJIT.Allocation.ValidPartition.internalNonOverlap' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.internalNonOverlap

/- Legal cuts and split preservation -/

/-- info: 'CloverJIT.Allocation.Slice.LegalCut.unassigned' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.LegalCut.unassigned

/-- info: 'CloverJIT.Allocation.Slice.LegalCut.selected' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.LegalCut.selected

/-- info: 'CloverJIT.Allocation.ValidPartition.split' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.split

/-- info: 'CloverJIT.Allocation.Assignment.split_occupants' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_occupants

/-- info: 'CloverJIT.Allocation.Assignment.split_preserves_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_preserves_valid

/- Structural splittability and minimum coverage -/

/-- info: 'CloverJIT.Allocation.Slice.mem_legalCuts' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.mem_legalCuts

/-- info: 'CloverJIT.Allocation.Slice.legalCuts_nodup' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.legalCuts_nodup

/-- info: 'CloverJIT.Allocation.Slice.findCut_location' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.findCut_location

/-- info: 'CloverJIT.Allocation.ValidPartition.findCut_legal' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.findCut_legal

/-- info: 'CloverJIT.Allocation.ValidPartition.splittable_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.splittable_iff

/-- info: 'CloverJIT.Allocation.ValidPartition.unsplittable_minimum' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.unsplittable_minimum

/- Priority stability, atomic eviction and placement -/

/-- info: 'CloverJIT.Allocation.Assignment.snapshot_eq' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.snapshot_eq

/-- info: 'CloverJIT.Allocation.Slice.priority_location' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.priority_location

/-- info: 'CloverJIT.Allocation.ValidPartition.mandatory_rank' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.mandatory_rank

/-- info: 'CloverJIT.Allocation.Assignment.place_parts' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.place_parts

/-- info: 'CloverJIT.Allocation.Assignment.install_selected' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.install_selected

/-- info: 'CloverJIT.Allocation.Assignment.install_other' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.install_other

/-- info: 'CloverJIT.Allocation.Assignment.install_shape' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.install_shape

/-- info: 'CloverJIT.Allocation.Assignment.place_priorities' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.place_priorities

/-- info: 'CloverJIT.Allocation.Assignment.permits_victim' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.permits_victim

/-- info: 'CloverJIT.Allocation.Assignment.install_occupants' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.install_occupants

/-- info: 'CloverJIT.Allocation.Assignment.install_preserves_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.install_preserves_valid

/-- info: 'CloverJIT.Allocation.Assignment.place_preserves_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.place_preserves_valid

/- Strategy interface, step recording and replay -/

/-- info: 'CloverJIT.Allocation.Assignment.unassigned_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.unassigned_iff

/-- info: 'CloverJIT.Allocation.Assignment.unfinished_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.unfinished_iff

/-- info: 'CloverJIT.Allocation.Assignment.complete_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.complete_iff

/-- info: 'CloverJIT.Allocation.Assignment.blocked_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.blocked_iff

/-- info: 'CloverJIT.Allocation.Assignment.tryStep_failed_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.tryStep_failed_iff

/-- info: 'CloverJIT.Allocation.Assignment.tryStep_action' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.tryStep_action

/-- info: 'CloverJIT.Allocation.PermittedStep.unassigned' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PermittedStep.unassigned

/-- info: 'CloverJIT.Allocation.PermittedStep.replay_record' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PermittedStep.replay_record

/-- info: 'CloverJIT.Allocation.PermittedStep.preserves_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PermittedStep.preserves_valid

/-- info: 'CloverJIT.Allocation.Strategy.initial_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Strategy.initial_valid

/- Reference selection and completeness of finite placement and cut probes -/

/-- info: 'CloverJIT.Allocation.Assignment.legalPlacements_sound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.legalPlacements_sound

/-- info: 'CloverJIT.Allocation.Assignment.legalPlacements_complete' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.legalPlacements_complete

/-- info: 'CloverJIT.Allocation.Assignment.legalPlacements_nodup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.legalPlacements_nodup

/-- info: 'CloverJIT.Allocation.ReferenceStrategy.select' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ReferenceStrategy.select

/-- info: 'CloverJIT.Allocation.WellFormedBundle.occurrence_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.WellFormedBundle.occurrence_valid

/-- info: 'CloverJIT.Allocation.Assignment.permits_same_storage' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.permits_same_storage

/-- info: 'CloverJIT.Allocation.Assignment.permits_fresh' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.permits_fresh

/-- info: 'CloverJIT.Allocation.ReferenceStrategy.fresh_succeeds' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ReferenceStrategy.fresh_succeeds

/-- info: 'CloverJIT.Allocation.ReferenceStrategy.probe_complete' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ReferenceStrategy.probe_complete

/-- info: 'CloverJIT.Allocation.Strategy.reference' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Strategy.reference

/-- info: 'CloverJIT.Allocation.ValidPartition.slice_bound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.slice_bound

/-- info: 'CloverJIT.Allocation.Assignment.Partitioned.indexBound' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Partitioned.indexBound

/-- info: 'CloverJIT.Allocation.Assignment.split_budget' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_budget

/-- info: 'CloverJIT.Allocation.Assignment.place_budget' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.place_budget

/-- info: 'CloverJIT.Allocation.Assignment.place_pendingBits' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.place_pendingBits

/-- info: 'CloverJIT.Allocation.PermittedStep.decreases' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PermittedStep.decreases

/-- info: 'CloverJIT.Allocation.Strategy.run' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Strategy.run

/-- info: 'CloverJIT.Allocation.Strategy.run_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Strategy.run_correct

/-- info: 'CloverJIT.Allocation.ValidPartition.reconstruct' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.reconstruct

/-- info: 'CloverJIT.Allocation.Assignment.Partitioned.conserved' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Partitioned.conserved

/-- info: 'CloverJIT.Allocation.Assignment.Partitioned.mem_scan' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Partitioned.mem_scan

/-- info: 'CloverJIT.Allocation.Assignment.Partitioned.owner_eq' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Partitioned.owner_eq

/-- info: 'CloverJIT.Allocation.Assignment.Partitioned.unique_owner' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Partitioned.unique_owner

/-- info: 'CloverJIT.Allocation.Feasible.fixed_compatible' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Feasible.fixed_compatible

/-- info: 'CloverJIT.Allocation.Assignment.Valid.positive_rank' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Valid.positive_rank

/-- info: 'CloverJIT.Allocation.Assignment.Partitioned.pending_ne_assigned' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Partitioned.pending_ne_assigned

/-- info: 'CloverJIT.Allocation.Assignment.permits_fixed' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.permits_fixed

/-- info: 'CloverJIT.Allocation.Occurrence.blocker_covers' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Occurrence.blocker_covers

/-- info: 'CloverJIT.Allocation.Assignment.Partitioned.blockers_distinct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Partitioned.blockers_distinct

/-- info: 'CloverJIT.Allocation.Assignment.exists_unblocked_candidate' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.exists_unblocked_candidate

/-- info: 'CloverJIT.Allocation.Assignment.exists_register_placement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.exists_register_placement

/-- info: 'CloverJIT.Allocation.Assignment.progress' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.progress

/-- info: 'CloverJIT.Allocation.Strategy.run_complete' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Strategy.run_complete

/-- info: 'CloverJIT.Allocation.allocation_complete' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.allocation_complete

/-- info: 'CloverJIT.Allocation.supplyingDefinition.atUse' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.supplyingDefinition.atUse

/-- info: 'CloverJIT.Allocation.ValidPartition.splitSource' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.splitSource

/-- info: 'CloverJIT.Allocation.Assignment.publishedAnchors' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.publishedAnchors

/-- info: 'CloverJIT.Allocation.Assignment.lookup_occurrence' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.lookup_occurrence

/-- info: 'CloverJIT.Allocation.Publication.edgeMove_binding' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.edgeMove_binding

/-- info: 'CloverJIT.Allocation.Publication.split_binding' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.split_binding

/-- info: 'CloverJIT.Allocation.Publication.group_keys' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.group_keys

/-- info: 'CloverJIT.Allocation.Publication.group_lookup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.group_lookup

/-- info: 'CloverJIT.Allocation.Assignment.publish_splits' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.publish_splits

/-- info: 'CloverJIT.Allocation.Assignment.publish_edge' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.publish_edge

/-- info: 'CloverJIT.Allocation.Assignment.usesLocation' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.usesLocation

/-- info: 'CloverJIT.Allocation.Assignment.LocationsLegal.used_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.LocationsLegal.used_valid

/-- info: 'CloverJIT.Allocation.FrameLayoutLaws.sameSlot' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.FrameLayoutLaws.sameSlot

/-- info: 'CloverJIT.Allocation.FrameLayoutLaws.reflects' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.FrameLayoutLaws.reflects

/-- info: 'CloverJIT.Allocation.FrameLayoutLaws.project_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.FrameLayoutLaws.project_iff

/-- info: 'CloverJIT.Allocation.Occupant.project_conflicts' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Occupant.project_conflicts

/-- info: 'CloverJIT.Allocation.Assignment.ConflictFree.project' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.ConflictFree.project

/-- info: 'CloverJIT.Allocation.Assignment.LocationsLegal.used_accepts' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.LocationsLegal.used_accepts

/-- info: 'CloverJIT.Allocation.Assignment.LocationsLegal.used_fixedCell' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.LocationsLegal.used_fixedCell

/-- info: 'CloverJIT.Allocation.FrameLayoutLaws.storage_eq' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.FrameLayoutLaws.storage_eq

/-- info: 'CloverJIT.Allocation.Assignment.compatibleStorage' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.compatibleStorage

/-- info: 'CloverJIT.Allocation.Assignment.lookup_storage' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.lookup_storage

/-- info: 'CloverJIT.Allocation.Publication.transfer_storage' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.transfer_storage

/-- info: 'CloverJIT.Allocation.Assignment.compatibleSequence' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.compatibleSequence

/-- info: 'CloverJIT.Allocation.ValidPartition.run_nonempty' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.run_nonempty

/-- info: 'CloverJIT.Allocation.ValidPartition.origin_covered' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.origin_covered

/-- info: 'CloverJIT.Allocation.Assignment.originKeys_nodup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.originKeys_nodup

/-- info: 'CloverJIT.Allocation.Publication.group_destinations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.group_destinations

/-- info: 'CloverJIT.Allocation.Assignment.splitKeys_sublist' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.splitKeys_sublist

/-- info: 'CloverJIT.Allocation.Assignment.split_destinations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_destinations

/-- info: 'CloverJIT.Allocation.Assignment.assignedOrigins_keys' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.assignedOrigins_keys

/-- info: 'CloverJIT.Allocation.Assignment.definitionAnchor_eq' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.definitionAnchor_eq

/-- info: 'CloverJIT.Allocation.Assignment.result_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.result_origin

/-- info: 'CloverJIT.Allocation.Publication.edgeKeys_nodup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.edgeKeys_nodup

/-- info: 'CloverJIT.Allocation.Assignment.edge_destinations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_destinations

/-- info: 'CloverJIT.Allocation.Publication.splitSequence_exact' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.splitSequence_exact

/-- info: 'CloverJIT.Allocation.Publication.edgeSequence_exact' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.edgeSequence_exact

/-- info: 'CloverJIT.Allocation.Publication.contains_splitSequence' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.contains_splitSequence

/-- info: 'CloverJIT.Allocation.Publication.contains_edgeSequence' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.contains_edgeSequence

/-- info: 'CloverJIT.Allocation.Publication.ContainsSequence.append' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.ContainsSequence.append

/-- info: 'CloverJIT.Allocation.Assignment.publish_unique' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.publish_unique

/-- info: 'CloverJIT.Allocation.Assignment.compatibleExitEdge' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.compatibleExitEdge

/-- info: 'CloverJIT.Allocation.Slice.mem_sources_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Slice.mem_sources_iff

/-- info: 'CloverJIT.Allocation.ValidPartition.run_supplier' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.run_supplier

/-- info: 'CloverJIT.Allocation.ValidPartition.last_supplier' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.last_supplier

/-- info: 'CloverJIT.Allocation.ValidPartition.first_incoming' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.first_incoming

/-- info: 'CloverJIT.Allocation.ValidPartition.split_suppliers' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.split_suppliers

/-- info: 'CloverJIT.Allocation.Publication.group_lookup_getD' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.group_lookup_getD

/-- info: 'CloverJIT.Allocation.ValidPartition.incoming_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.incoming_origin

/-- info: 'CloverJIT.Allocation.Publication.effect_of_written' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.effect_of_written

/-- info: 'CloverJIT.Allocation.Publication.effect_of_unwritten' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.effect_of_unwritten

/-- info: 'CloverJIT.Allocation.Assignment.continuing_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.continuing_origin

/-- info: 'CloverJIT.Allocation.Assignment.receiving_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.receiving_origin

/-- info: 'CloverJIT.Allocation.Assignment.split_preserves_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_preserves_agreement

/-- info: 'CloverJIT.Allocation.Assignment.DefinitionsApplied.unique' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.DefinitionsApplied.unique

/-- info: 'CloverJIT.Allocation.Run.availableBefore_succ_iff' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Run.availableBefore_succ_iff

/-- info: 'CloverJIT.Allocation.Assignment.mem_assignedRuns' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.mem_assignedRuns

/-- info: 'CloverJIT.Allocation.Assignment.assignedRun_nonempty' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.assignedRun_nonempty

/-- info: 'CloverJIT.Allocation.Assignment.assignedRuns_disjoint' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.assignedRuns_disjoint

/-- info: 'CloverJIT.Allocation.Assignment.occupiedStorage_nodup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.occupiedStorage_nodup

/-- info: 'CloverJIT.Allocation.Assignment.occupyingRun_eq' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.occupyingRun_eq

/-- info: 'CloverJIT.Allocation.Assignment.occupying_definition' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.occupying_definition

/-- info: 'CloverJIT.Allocation.Assignment.definitions_preserve_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.definitions_preserve_agreement

/-- info: 'CloverJIT.Allocation.Assignment.same_bundle_index' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.same_bundle_index

/-- info: 'CloverJIT.Allocation.Assignment.originKey_owner' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.originKey_owner

/-- info: 'CloverJIT.Allocation.Assignment.mem_split_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.mem_split_iff

/-- info: 'CloverJIT.Allocation.ValidPartition.use_run' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.use_run

/-- info: 'CloverJIT.Allocation.Bundle.containsGroup.use_supplier' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Bundle.containsGroup.use_supplier

/-- info: 'CloverJIT.Allocation.Assignment.use_observes_definition' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.use_observes_definition

/-- info: 'CloverJIT.Allocation.Assignment.mem_bundleRuns' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.mem_bundleRuns

/-- info: 'CloverJIT.Allocation.Assignment.mem_assignedOrigins_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.mem_assignedOrigins_iff

/-- info: 'CloverJIT.Allocation.Assignment.split_read' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_read

/-- info: 'CloverJIT.Allocation.Publication.traceReads_of_lookup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.traceReads_of_lookup

/-- info: 'CloverJIT.Allocation.Assignment.split_typing' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_typing

/-- info: 'CloverJIT.Allocation.Assignment.same_key' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.same_key

/-- info: 'CloverJIT.Allocation.Publication.edgeTransfer_binding' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.edgeTransfer_binding

/-- info: 'CloverJIT.Allocation.Assignment.mem_edge_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.mem_edge_iff

/-- info: 'CloverJIT.Allocation.Assignment.edge_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_origin

/-- info: 'CloverJIT.Allocation.Assignment.edge_binding_effect' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_binding_effect

/-- info: 'CloverJIT.Allocation.LiveRangeScan.edge_argument' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.LiveRangeScan.edge_argument

/-- info: 'CloverJIT.Allocation.Assignment.edge_use_value' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_use_value

/-- info: 'CloverJIT.Allocation.Assignment.edge_binding_value' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_binding_value

/-- info: 'CloverJIT.Allocation.Assignment.edge_parameter_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_parameter_agreement

/-- info: 'CloverJIT.Allocation.Assignment.same_index' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.same_index

/-- info: 'CloverJIT.Allocation.ValidPartition.entry_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.ValidPartition.entry_origin

/-- info: 'CloverJIT.Allocation.Assignment.lookup_definition_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.lookup_definition_origin

/-- info: 'CloverJIT.Allocation.Assignment.successor_entry_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.successor_entry_agreement

/-- info: 'CloverJIT.Allocation.LiveRangeScan.edge_types_agree' does not depend on any axioms -/
#guard_msgs in
#print axioms CloverJIT.Allocation.LiveRangeScan.edge_types_agree

/-- info: 'CloverJIT.Allocation.Assignment.successor_entry_typing' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.successor_entry_typing

/-- info: 'CloverJIT.Allocation.LiveRangeScan.common_exit' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.LiveRangeScan.common_exit

/-- info: 'CloverJIT.Allocation.Assignment.edge_read' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_read

/-- info: 'CloverJIT.Allocation.Assignment.edge_typing' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.edge_typing

/-- info: 'CloverJIT.Allocation.Assignment.exit_edge_typing' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.exit_edge_typing

/-- info: 'CloverJIT.Allocation.Assignment.split_typeConsistent' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_typeConsistent

/-- info: 'CloverJIT.Allocation.Assignment.exit_edge_typeConsistent' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.exit_edge_typeConsistent

/-- info: 'CloverJIT.Allocation.Assignment.split_validSequence' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_validSequence

/-- info: 'CloverJIT.Allocation.Assignment.exit_edge_validSequence' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.exit_edge_validSequence

/-- info: 'CloverJIT.Allocation.Publication.placeBlocks_at' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.placeBlocks_at

/-- info: 'CloverJIT.Allocation.Publication.placeBlock_originals' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.placeBlock_originals

/-- info: 'CloverJIT.Allocation.Publication.placeBlock_at' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.placeBlock_at

/-- info: 'CloverJIT.Allocation.Assignment.placeBlock_validSchedule' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.placeBlock_validSchedule

/-- info: 'CloverJIT.Allocation.Assignment.placeBlocks_validSchedule' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.placeBlocks_validSchedule

/-- info: 'CloverJIT.Allocation.Assignment.materialize_sound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.materialize_sound

/-- info: 'CloverJIT.Allocation.allocation_materialize_sound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.allocation_materialize_sound

/-- info: 'CloverJIT.Allocation.Assignment.Agrees.of_refines' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.Agrees.of_refines

/-- info: 'CloverJIT.Allocation.copies_at' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.copies_at

/-- info: 'CloverJIT.Allocation.Assignment.materialized_instruction_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.materialized_instruction_agreement

/-- info: 'CloverJIT.Allocation.Assignment.late_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.late_agreement

/-- info: 'CloverJIT.Allocation.Assignment.materialized_use_observes_definition' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.materialized_use_observes_definition

/-- info: 'CloverJIT.Allocation.Assignment.exit_edge_preserves_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.exit_edge_preserves_agreement

/-- info: 'CloverJIT.Allocation.Assignment.materialized_successor_entry_agreement' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.materialized_successor_entry_agreement

/-- info: 'CloverJIT.Allocation.Assignment.definition_origin' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.definition_origin

/-- info: 'CloverJIT.Allocation.Assignment.selected_definition' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.selected_definition

/-- info: 'CloverJIT.Allocation.Assignment.mem_definitionWrites_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.mem_definitionWrites_iff

/-- info: 'CloverJIT.Allocation.Assignment.published_definitionsApplied' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.published_definitionsApplied

/-- info: 'CloverJIT.Allocation.Assignment.state_before_agrees' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.state_before_agrees

/-- info: 'CloverJIT.Allocation.Assignment.provenance_after_agrees' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.provenance_after_agrees

/-- info: 'CloverJIT.Allocation.Assignment.published_uses_observe_definitions' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.published_uses_observe_definitions

/-- info: 'CloverJIT.Allocation.Assignment.published_edges_observe_definitions' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.published_edges_observe_definitions

/-- info: 'CloverJIT.Allocation.Assignment.published_locations_legal' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.published_locations_legal

/-- info: 'CloverJIT.Allocation.Assignment.publish_agrees_with_scan' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.publish_agrees_with_scan

/-- info: 'CloverJIT.Allocation.allocation_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.allocation_correct

/-- info: 'CloverJIT.Allocation.PackingCorrect.packed_use' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PackingCorrect.packed_use

/-- info: 'CloverJIT.Allocation.Publication.split_attachment' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.split_attachment

/-- info: 'CloverJIT.Allocation.Assignment.split_in_block' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.split_in_block

/-- info: 'CloverJIT.Allocation.Assignment.published_split_placed' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.published_split_placed

/-- info: 'CloverJIT.Allocation.Publication.edge_attachment' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Publication.edge_attachment

/-- info: 'CloverJIT.Allocation.Assignment.published_edge_placed' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.published_edge_placed

/- Concrete differential target. The shared partialOverlap predicate
   brings in Classical.choice through Boolean inequality on Int offsets.
   The abstract allocator theorems above remain independent of it. -/

/-- info: 'CloverJIT.AllocationDifferential.targetLaws' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.targetLaws

/-- info: 'CloverJIT.AllocationDifferential.physicalScratchExcluded' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.physicalScratchExcluded

/-- info: 'CloverJIT.AllocationDifferential.summarize_accepts' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.summarize_accepts

/-- info: 'CloverJIT.AllocationDifferential.frameLayoutLaws' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.frameLayoutLaws

/-- info: 'CloverJIT.AllocationDifferential.firstAnchors_unique' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.firstAnchors_unique

/-- info: 'CloverJIT.AllocationDifferential.canonical_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.canonical_correct

/-- info: 'CloverJIT.AllocationDifferential.assignmentKey_eq_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.assignmentKey_eq_iff

/-- info: 'CloverJIT.AllocationDifferential.visited_insert' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.visited_insert

/-- info: 'CloverJIT.Allocation.Assignment.mem_successors_iff' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.mem_successors_iff

/-- info: 'CloverJIT.Allocation.Assignment.successors_sound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.successors_sound

/-- info: 'CloverJIT.Allocation.Assignment.successors_place_complete' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.Assignment.successors_place_complete

/-- info: 'CloverJIT.Allocation.PermittedStep.extend_replay' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Allocation.PermittedStep.extend_replay

/-- info: 'CloverJIT.AllocationDifferential.search' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.search

/-- info: 'CloverJIT.AllocationDifferential.eightByteSpills_of_width' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.eightByteSpills_of_width

/-- info: 'CloverJIT.AllocationDifferential.allocationScore' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.AllocationDifferential.allocationScore
