import CloverJIT.CompositionProofs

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
