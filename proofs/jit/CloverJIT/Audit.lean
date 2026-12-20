import CloverJIT.CompositionProofs
import CloverJIT.ResolverProofs
import CloverJIT.SequenceProofs
import CloverJIT.BlockProofs

/- Guard the transitive axiom dependencies of the public claims in the default build.
   Proof holes and new assumptions must fail the audit. -/

/-- info: 'CloverJIT.mem_distinctDestinations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.mem_distinctDestinations

/-- info: 'CloverJIT.distinctDestinations_nodup' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.distinctDestinations_nodup

/-- info: 'CloverJIT.compose_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.compose_correct

/-- info: 'CloverJIT.compose_locations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.compose_locations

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

/-- info: 'CloverJIT.Resolver.readers_unchanged' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.Resolver.readers_unchanged

/-- info: 'CloverJIT.step_preserves_valid' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.step_preserves_valid

/-- info: 'CloverJIT.step_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.step_correct

/-- info: 'CloverJIT.lowerSequence_correct' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_correct

/-- info: 'CloverJIT.lowerSequence_locations' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.lowerSequence_locations

/-- info: 'CloverJIT.schedule_coverage' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.schedule_coverage

/-- info: 'CloverJIT.Terminator.atArm_map' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Terminator.atArm_map

/-- info: 'CloverJIT.Block.atPosition_map' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Block.atPosition_map

/-- info: 'CloverJIT.Block.map_comp' depends on axioms: [propext] -/
#guard_msgs in
#print axioms CloverJIT.Block.map_comp

/-- info: 'CloverJIT.materialize_sound' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.materialize_sound

/-- info: 'CloverJIT.materialize_preserves_originals' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.materialize_preserves_originals

/-- info: 'CloverJIT.materialize_preserves_terminator' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in
#print axioms CloverJIT.materialize_preserves_terminator
