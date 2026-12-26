# Proven register allocation implementation plan

**Status** The [register allocator](jit-register-allocation.md)
is in production. See the [verification record](#verification-record) for
the tested revision and the remaining review and documentation work.

## 1. Scanned problem and minimum coverage

The [model](../proofs/jit/CloverJIT/Allocation/Problem.lean),
[proofs](../proofs/jit/CloverJIT/Allocation/ProblemProofs.lean) and
[examples](../proofs/jit/CloverJIT/Allocation/ProblemExamples.lean) live in
`CloverJIT.Allocation`. They reuse the materializer's
[target](../proofs/jit/CloverJIT/Transfer.lean) and
[instruction IDs](../proofs/jit/CloverJIT/Block.lean).

- [x] Reuse the materializer's target, allocation types and storage identities.
  Define the additional allocator inputs for finite ABI register choices,
  decidable interference and fresh spill slots by size. Keep
  logical slot IDs separate from physical frame offsets. Use the shared
  `Target.width` for both fresh slot creation and spill eligibility.
  Frame padding cannot change the size class.
- [x] Distinguish `GPR64Tagged` from `GPR64Raw` in the Lean target and
  differential format. Check that the two types cannot merge or connect,
  but share register eligibility, scratch registers and eight-byte storage.
  Every slice inherits its bundle's type, even when it has no occurrences.
- [x] Implement numerical positions, Early, Late, Next, half-open intervals
  and minimum coverage. Prove nonemptiness, containment within one instruction
  and the four [timing cases](jit-register-allocation.md#minimum-coverage).
- [x] Define anchors, explicit occurrence kinds, location requirements and
  register preferences. Store one allocation type and **one occurrence list**
  per live range. Derive connection anchors from IDs and indices.
  Construct `LiveRangeScan` from ranges and connections.
- [x] Define [WellFormedRange](jit-register-allocation.md#well-formed-allocation-problems)
  and an executable decision procedure. Prove that a valid list decomposes as
  `d :: uses`, where `d` is a definition and every remaining occurrence is a
  use. Check ordering, `Next(d) ≤ Early(u)` for each use, target requirements
  and the absence of uses for temporaries and clobbers.
- [x] Compute the interval from the definition through the last required
  position. Prove that it is contiguous and covers every occurrence, including
  a lone definition. Derive the supplying definition of each use.
- [x] Lift to `WellFormed` by checking global anchor uniqueness and connection
  roles, timing, indices and identical allocation types. Accept overlapping
  connected ranges. Keep graph completeness and instruction fidelity outside
  the predicate.
- [x] Run examples for a lone clobber, a Late use, repeated operands at one
  position and a loop edge. Reject an empty list, a leading use, a second
  definition, a premature use, duplicate anchors and a mismatched edge type.

**Exit check** A small scan can be evaluated in Lean and its range coverage
proved correct without packing, a CFG or a strategy.

## 2. Backend feasibility

The [executable checks](../proofs/jit/CloverJIT/Allocation/Feasibility.lean)
supply the bounds for the [counting lemma](../proofs/jit/CloverJIT/Allocation/FeasibilityProofs.lean).
The [examples](../proofs/jit/CloverJIT/Allocation/FeasibilityExamples.lean)
include an instance of the target laws.

- [x] Implement [Feasible](jit-register-allocation.md#backend-feasibility-contract)
  over the original occurrences. Check fixed compatibility and one capacity
  bound per flexible register demand, including entry and exit positions.
- [x] State target laws for storage aliases, disjoint register classes and
  scratch exclusion. Reuse milestone 1's fresh spill slot theorem.
- [x] After reserving fixed storage, count each flexible occurrence separately.
  Use the selected demand’s minimum interval directly in the counting proof.
- [x] Prove the counting lemma. If every blocker accounts for a distinct
  demand other than the selected occurrence, a candidate remains unblocked.
  This replaces constructing a complete local assignment.
- [x] Exercise a feasible call, incompatible fixed uses and a call passing
  both phase counts with no register free throughout. Keep a well-formed
  but infeasible example for the failure path.

## 3. Immutable packing

The [packer](../proofs/jit/CloverJIT/Allocation/Packing.lean) accepts an
ordered list of anchor pairs. The [proofs](../proofs/jit/CloverJIT/Allocation/PackingProofs.lean)
establish `pack_correct` for every request sequence under `WellFormed`.
The [examples](../proofs/jit/CloverJIT/Allocation/PackingExamples.lean)
check the resulting occurrence order and ownership.

- [x] Promote each range to a singleton list. Merge whole live ranges in
  interval order when allocation types agree and physical coverage is
  disjoint. Parameterize the order of merge requests.
- [x] Prove that any request sequence preserves the scanned ranges exactly
  once in nonempty, ordered lists of disjoint ranges of one type per list.
  Include rejected requests and an empty request sequence.
- [x] [Flatten each final list](jit-register-allocation.md#finalizing-bundles)
  once into an immutable bundle. Prove `WellFormedBundle` and
  [PackingCorrect](jit-register-allocation.md#packing-correctness),
  preserving anchors, occurrence order within each range and each
  definition with exactly its uses.
- [x] Check touching intervals, gaps, backedges, a reused input still live
  after its instruction and incompatible fixed requirements in disjoint
  ranges. A rejected merge must leave the connection available to publication.

## 4. Assignment state and executable steps

- [x] **4a. Assignment representation and initialization.** Keep packed
  bundles immutable. Store a half-open occurrence index range, optional
  incoming point and typed location in each [slice](../proofs/jit/CloverJIT/Allocation/Assignment.lean).
  Derive outgoing points from adjacency. [Prove](../proofs/jit/CloverJIT/Allocation/AssignmentProofs.lean)
  that one unassigned slice per bundle forms a valid partition. Check
  [repeated destinations and empty slices](../proofs/jit/CloverJIT/Allocation/AssignmentExamples.lean).
- [x] **4b. Coverage, requirements and interference.** Derive [coverage and
  location eligibility](../proofs/jit/CloverJIT/Allocation/Validity.lean)
  directly from occurrences. [Prove](../proofs/jit/CloverJIT/Allocation/ValidityProofs.lean)
  initial validity, unique occurrence ownership, the slice grammar, exact
  interval origins and internal non-overlap. Check [conflicts within and
  across bundles](../proofs/jit/CloverJIT/Allocation/ValidityExamples.lean).
- [x] **4c. Split.** Check [legal cuts](../proofs/jit/CloverJIT/Allocation/Split.lean)
  and replace one unassigned slice with two. [Prove](../proofs/jit/CloverJIT/Allocation/SplitProofs.lean)
  that successful splits preserve `Valid` and leave the occupant list unchanged.
  [Test](../proofs/jit/CloverJIT/Allocation/SplitExamples.lean) independent definitions,
  fresh and repeated points, empty slices, assigned neighbours and illegal cuts.
- [x] **4d. Splittability.** Return a [fallback cut](../proofs/jit/CloverJIT/Allocation/Splittability.lean)
  with at most one occurrence lookup. Define `splittable` by its presence.
  [Prove](../proofs/jit/CloverJIT/Allocation/SplittabilityProofs.lean) that the
  witness is legal and the test complete for unassigned slices in a valid
  partition. Derive minimum coverage for every nonempty unsplittable slice.
  [Test](../proofs/jit/CloverJIT/Allocation/SplittabilityExamples.lean) a
  splittable Late use already at minimum coverage.
- [x] **4e. Eviction priority and Place.** Compute [eviction priority](../proofs/jit/CloverJIT/Allocation/Place.lean)
  from structural rank and a fixed rank-zero weight function of the
  selected occurrences and physical coverage. Lean derives eviction priorities
  on demand. C++ can cache them when creating each slice.
  [Prove](../proofs/jit/CloverJIT/Allocation/PlaceProofs.lean) that placement
  preserves eviction priorities, evicts only occupants with strictly lower
  eviction priority, leaves nonconflicting assignments intact and preserves
  `Valid`. Apply the same eviction rule to logical spill slots.
- [x] Exercise both steps with concrete states. Reject dangling endpoints,
  illegal locations and ties in eviction priority. [Test](../proofs/jit/CloverJIT/Allocation/PlaceExamples.lean)
  one full interval displacing two half intervals, conflicting siblings,
  fixed stack cells and fresh and reused spill slots.

## 5. Strategy, termination and progress

- [x] **5a. Strategy interface.** Define [`select` and `choose`](../proofs/jit/CloverJIT/Allocation/Strategy.lean)
  with the bundle facts supplied by `PackingCorrect.valid`. Require a
  permitted step or proof that no action succeeds on the selected slice.
  Keep the action, computed successor and proof in `PermittedStep`.
  [Prove](../proofs/jit/CloverJIT/Allocation/StrategyProofs.lean) preservation
  and exact replay. [Replay a trace](../proofs/jit/CloverJIT/Allocation/StrategyExamples.lean)
  retaining only the slice ID and action for each step.
- [x] **5b. Executable reference strategy.** [Select the first pending
  slice](../proofs/jit/CloverJIT/Allocation/ReferenceStrategy.lean) in
  bundle order. Probe its fixed location or the target register list,
  then use a fresh spill slot when permitted or try `findCut`.
  [Prove](../proofs/jit/CloverJIT/Allocation/ReferenceStrategyProofs.lean)
  that failed probes rule out every permitted action without assuming
  feasibility. [Exercise](../proofs/jit/CloverJIT/Allocation/ReferenceStrategyExamples.lean)
  placement, eviction, fresh spills, splitting and justified failure.
- [x] **5c. [Termination measure](../proofs/jit/CloverJIT/Allocation/Termination.lean).**
  Bound slices per bundle by occurrence count plus possible transfer
  positions. Prove `PermittedStep.decreases` for any valid assignment.
  `Split` spends one unit of budget. `Place` decreases the pending bits
  ordered by eviction priority at fixed budget, even when it evicts several slices.
- [x] **5d. [Allocation loop](../proofs/jit/CloverJIT/Allocation/Loop.lean).**
  Run any permitted strategy by well-founded recursion. Prove that the final
  assignment is valid, the outcome is complete or identifies a blocked
  unassigned slice, and replay reproduces the assignment in either case.
  [Exercise the reference strategy](../proofs/jit/CloverJIT/Allocation/ReferenceStrategyExamples.lean)
  through completion and justified failure.
- [x] **5e.1. [Occurrence ownership](../proofs/jit/CloverJIT/Allocation/Ownership.lean).**
  Reconstruct each bundle's ordered occurrence list from its slices.
  Combine `Partitioned` with `PackingCorrect` to recover the typed scan
  entries up to permutation and prove unique ownership of each scanned
  anchor. No placement or allocation history is required.
- [x] **5e.2. [Classify blocked slices](../proofs/jit/CloverJIT/Allocation/Progress.lean).**
  Exclude legal cuts, fresh spills and fixed placements from the blocked
  case on feasible inputs. Lift fixed compatibility to distinct scanned
  occurrences before comparing storage. Every remaining blocked slice
  has one `AnyRegister` occurrence and its minimum physical coverage.
- [x] **5e.3. [Flexible register placement](../proofs/jit/CloverJIT/Allocation/RegisterProgress.lean).**
  Collect assigned flexible occurrences of the same register class whose
  minimum coverage contains the selected interval. Apply the
  [counting lemma](#2-backend-feasibility) to their distinct anchors.
  Prove that every conflict on the resulting candidate has lower rank,
  even when the conservative list includes evictable occupants.
- [x] **5e.4. [Progress](jit-register-allocation.md#progress-for-any-unassigned-slice).**
  Prove [`Assignment.progress`](../proofs/jit/CloverJIT/Allocation/Completion.lean)
  for every pending slice under packing correctness, validity and feasibility.
  Rule out blocked outcomes for every permitted strategy. Combine with
  `pack_correct` to prove complete, valid assignment and exact replay from
  a well-formed, feasible scan for arbitrary merge requests.
- [x] [Run the same scans](../proofs/jit/CloverJIT/Allocation/ReferenceStrategyExamples.lean)
  in forward and reverse selection order. Check eviction, splitting, spilling,
  and justified failure for contradictory fixed locations. Exercise packing
  followed by splitting on a merged bundle.

## 6. Publication and materialization

- [x] Derive the unique source for each split point from the final partition.
  Prove the supplying definition is preserved through empty slices and
  repeated cuts. [ValueFlow.lean](../proofs/jit/CloverJIT/Allocation/ValueFlow.lean)
  uses the definition anchor for identity and its position for the timing
  bound. The proof needs no split history.
- [x] Build [occurrence assignments](jit-register-allocation.md#occurrence-assignments)
  and derive one parallel set per point. Include every supplied edge pair,
  even after a rejected merge. Remove identities after projecting locations.
  [Publication](../proofs/jit/CloverJIT/Allocation/Publication.lean) groups
  the materializer’s `Transfer` values by numerical position and edge ID.
  The [proofs](../proofs/jit/CloverJIT/Allocation/PublicationProofs.lean)
  relate the one-pass split scan to the unique source in the final partition.
  Packaging each list as a `ParallelTransfer` awaits destination uniqueness.
- [x] State the [frame layout contract](../proofs/jit/CloverJIT/Allocation/FrameLayout.lean)
  for locations used by assigned slices, including empty bridges. Require
  one aligned offset per used slot ID. Derive `sameSlot` from legal access
  widths and the target law that equal offsets and widths identify the
  same storage. Prove that projection preserves and reflects interference
  for legal assignments and leaves every pairwise conflict check unchanged.
- [x] Prove [storage compatibility](../proofs/jit/CloverJIT/Allocation/StorageCompatibility.lean)
  for all projected assigned locations. Trace fixed stack placements back
  through packing to their occurrences and apply `WellFormed.fixedAlias`.
  Show that published transfers use only that storage, so compatibility holds
  across complete sequences. Reuse `TargetLaws.scratchSafe` for scratch exclusion.
- [x] Prove [every physical interval covers its origin](../proofs/jit/CloverJIT/Allocation/ValidityProofs.lean),
  including an empty slice carrying a value between transfer points.
- [x] Prove that [assigned runs](../proofs/jit/CloverJIT/Allocation/OriginKeys.lean)
  sharing storage have disjoint intervals. Derive uniqueness of origin keys
  and of the occupying run at any position, including in partial assignments.
- [x] Prove [split destination uniqueness](../proofs/jit/CloverJIT/Allocation/SplitDestinations.lean).
  The split scan selects a sublist of origin keys. Grouping by position
  preserves destination uniqueness within each parallel set.
- [x] Prove [edge destination uniqueness](../proofs/jit/CloverJIT/Allocation/EdgeDestinations.lean).
  The entry position and projected storage determine the parameter anchor.
  Each arm binds distinct parameters. Prove uniqueness of the edge ID and
  destination storage pairs before removing identities. Filtering and
  grouping preserve uniqueness regardless of connection order.
- [x] [Package published transfers](../proofs/jit/CloverJIT/Allocation/PublishedSequences.lean)
  at lookup time. A missing key yields an empty sequence. A hit wraps the
  existing list in one `ParallelTransfer` using the destination uniqueness
  proof, which Lean erases. Prove storage compatibility across exit and edge
  phases without combining their moves.
- [x] [Identify each run’s supplying definition](../proofs/jit/CloverJIT/Allocation/RunSuppliers.lean)
  and define agreement on either side of a transfer. Prove that the final
  source run and every initial receiving run share the same supplier,
  including when a slice contains no occurrences.
- [x] [Recover bundle ownership from origin keys](../proofs/jit/CloverJIT/Allocation/OriginKeys.lean).
  The same row uniqueness argument works for occurrence anchors and pairs
  of start position and storage. All receipts in that bundle at that
  position share a source, so no split move can overwrite an omitted identity.
- [x] [Characterize storage origins for published split sequences](../proofs/jit/CloverJIT/Allocation/SplitOrigins.lean).
  A continuing run keeps its storage. Every receipt reads the incoming
  storage of its unique source, including when publication omits an identity.
- [x] [Prove that published split transfers preserve agreement](../proofs/jit/CloverJIT/Allocation/SplitAgreement.lean)
  over an arbitrary value domain. Cover continuing runs and incoming
  transfers. A definition starting at the boundary has yet to execute.
- [x] [Specify definition effects at a numerical position](../proofs/jit/CloverJIT/Allocation/Definitions.lean).
  Prove that any two states that write the specified definitions and
  preserve all other storage after transfers agree everywhere.
- [x] [Carry agreement across definitions](../proofs/jit/CloverJIT/Allocation/DefinitionAgreement.lean).
  A definition writes only its own run. Occupancy at `P` is availability
  before `P + 1`.
- [x] [Prove that uses read their supplying definitions](../proofs/jit/CloverJIT/Allocation/UseAgreement.lean).
  Packing preserves each scanned definition and its uses. After transfers
  at the use position, the owning run is available and its published
  location holds the value of that definition.
- [x] [Instantiate split agreement for values and types](../proofs/jit/CloverJIT/Allocation/SplitAgreement.lean).
  Definition writes and agreement use the allocation type and definition
  anchor. Values depend on the anchor in this execution. Types come
  directly from the bundle. Given incoming type agreement, prove
  `TraceReads` for the split sequence and agreement after it.
- [x] [Prove the physical effect of each edge binding](../proofs/jit/CloverJIT/Allocation/EdgeOrigins.lean).
  Each parameter receives its argument's contents from the state after
  common exit transfers. An omitted identity retains its storage because
  no other binding on that arm can write it.
- [x] [Connect edge bindings to predecessor values](../proofs/jit/CloverJIT/Allocation/EdgeValues.lean).
  Recover the argument use and its live range from the scan. Given
  agreement after the common exit transfers, each parameter receives
  the value of that range's definition in this predecessor execution.
- [x] [Identify every run covering successor entry](../proofs/jit/CloverJIT/Allocation/EntryOrigins.lean).
  Assume `EntryComplete` on the scan for the selected edge. Prove from
  the final partition that every run covering entry starts with a
  parameter definition supplied by that edge, including when the
  partition contains empty slices.
- [x] [Prove successor parameter agreement](../proofs/jit/CloverJIT/Allocation/EdgeValues.lean).
  `EdgeValuesAgree` relates the two executions on the selected arm. Each
  supplied parameter's published location then holds its successor value.
  This per-binding result does not require entry completeness.
- [x] [Establish successor entry value agreement](../proofs/jit/CloverJIT/Allocation/EntryAgreement.lean).
  With `EntryComplete` and `EdgeValuesAgree`, the selected edge establishes
  agreement for every run available before the first instruction's
  transfers. The edge itself supplies the parameter definitions.
- [x] [Establish successor entry type agreement](../proofs/jit/CloverJIT/Allocation/EntryAgreement.lean).
  Instantiate the same use and edge proofs with `expectedType`. Valid
  connections preserve allocation types, so `EdgeValuesAgree` holds
  automatically for types.
- [x] [Validate exit and edge reads](../proofs/jit/CloverJIT/Allocation/EdgeTyping.lean).
  Given type agreement before exit, prove `TraceReads` for the common
  exit transfers followed by the selected edge using `TraceReads.append_iff`.
  This includes reads that disappear during composition.
- [x] [Construct the incoming typing](../proofs/jit/CloverJIT/Allocation/IncomingTyping.lean).
  Instantiate the shared position induction with `expectedType` and an
  initially untyped state. The resulting state witnesses `TypeConsistent`
  for split sequences and for the common exit transfers followed by any
  selected edge. Dead storage may retain its last written type.
- [x] [Prove sequence validity](../proofs/jit/CloverJIT/Allocation/ValidSequences.lean).
  Combine type consistency and storage compatibility into the materializer's
  `ValidSequence` predicate for standalone splits and complete exit-plus-edge
  sequences.
- [x] [Place transfers in scanner order](../proofs/jit/CloverJIT/Allocation/BlockPlacement.lean).
  Start at zero and advance by two positions for entry, each body
  instruction, the terminator and exit. Preserve instruction IDs and
  branch targets. Prove exact placement at each materializer position
  and `ValidSchedule` for every block, assuming each arm's supplied
  bindings agree with the calculated exit.
- [x] [Prove every published split has an attachment point](../proofs/jit/CloverJIT/Allocation/SplitPlacement.lean).
  Assume the scanner places each range’s coverage within one block.
  Recover the supplying definition and use, bound the split strictly
  between the block start and exclusive stop, and locate its entire
  parallel phase at that numerical boundary in the placed schedule.
- [x] [Prove every published edge phase reaches its unique arm](../proofs/jit/CloverJIT/Allocation/EdgePlacement.lean).
  Require distinct IDs for outgoing arms, an existing arm for every
  supplied binding and matching exit positions. Locate the entire edge
  phase after the common exit sequence, allowing repeated arguments.
- [x] [Compose assignment and materialization](../proofs/jit/CloverJIT/Allocation/Materialization.lean).
  Apply [materialize_sound](../proofs/jit/CloverJIT/BlockProofs.lean) to
  each placed block. Given the target and frame layout laws and matching
  exits, sequential copies refine the published parallel schedule.
- [x] [Compose strategy execution and materialization](../proofs/jit/CloverJIT/Allocation/Materialization.lean).
  For a well-formed, feasible scan, arbitrary merge requests and any
  permitted strategy, prove completion, replay and block refinement for
  the same assignment. Frame layout laws apply to that assignment.
- [x] [Transport agreement through refinement](../proofs/jit/CloverJIT/Allocation/MaterializedAgreement.lean).
  Agreement observes program storage only. Use `Refines.values` to carry
  it from the parallel schedule to the sequential copies at a present
  materialized position.
- [x] [Prove materialized instruction uses observe their supplying definitions](../proofs/jit/CloverJIT/Allocation/MaterializedAgreement.lean).
  Given incoming agreement and matching exit positions, use the actual
  copies before a body instruction or terminator. Early uses read the
  resulting state. Late uses read it after the scanned Early definitions
  apply. Split positions are even, so no transfer intervenes.
- [x] [Establish successor entry agreement after materialization](../proofs/jit/CloverJIT/Allocation/MaterializedAgreement.lean).
  Given incoming agreement, matching exits, `EntryComplete` and
  `EdgeValuesAgree`, compose the parallel exit and edge proofs. Apply
  refinement once to the selected arm. The intermediate state can
  disappear when the two phases cancel.
- [x] [Derive definition writes from the scan and published occurrence map](../proofs/jit/CloverJIT/Allocation/DefinitionWrites.lean).
  At each numerical position, pair each definition’s published storage
  with its allocation type and anchor. For a completed, partitioned
  assignment with correct packing and unique origin keys, prove that
  applying these writes satisfies `DefinitionsApplied` for any value
  domain. Instantiate the update with definition anchors for provenance,
  allocation types for typing and supplied values for value agreement.
- [x] [Prove every use observes its supplying definition](../proofs/jit/CloverJIT/Allocation/Provenance.lean).
  Prove agreement before every numerical position for arbitrary initial
  storage and expected values. Execute the published split transfers,
  observe uses, then apply the scanned definitions. For provenance, start
  with empty storage and write definition anchors. Block parameters have
  their own anchors. Check incoming edges separately.
- [x] [Prove each supplied edge binding delivers its argument’s definition](../proofs/jit/CloverJIT/Allocation/Provenance.lean).
  From provenance after the common exit transfers, execute the selected
  arm’s parallel transfers. Read the published parameter location before
  introducing the parameter’s local anchor. Cover identity transfers and
  backedges without assuming agreement at the exit.
- [x] [Prove published location legality](../proofs/jit/CloverJIT/Allocation/PublicationProofs.lean).
  Look up every scanned occurrence by anchor. Its published location has
  the range’s allocation type and satisfies the occurrence’s requirement
  after projection, including when a spill becomes a stack access.
- [x] [Prove end-to-end allocator correctness](../proofs/jit/CloverJIT/Allocation/Correctness.lean).
  For any permitted strategy on a well-formed, feasible scan, prove
  completion, replay and assignment validity under the target and frame
  layout laws. For the same run, prove `Publication.AgreesWithScan` on
  the output and physical non-interference on the projected assignment.
  Relating the result to MachineSSA requires the
  scanner to represent definitions, uses, timing, constraints and all
  required edge connections faithfully. The backend must respect those
  constraints and implement any required SameAsInput fixups.
  Materialization separately requires matching block positions.
- [x] [Test publication](../proofs/jit/CloverJIT/Allocation/PublicationExamples.lean)
  with repeated arguments, a forwarded guard across two splits, swapped
  loop parameters and a branch whose exit transfers cancel on only one
  arm. Check [mixed-class slot reuse](../proofs/jit/CloverJIT/Allocation/FrameLayoutExamples.lean).

## 7. Lean and C++ comparison

- [x] **7a.1** Reuse the materializer's storage and access types in the
  [concrete allocation target](../proofs/jit/CloverJIT/AllocationDifferential/Target.lean).
  Prove the target laws for every valid configuration and show that all
  legally assigned registers exclude both physical scratch registers in
  their class, including assignments to slices without occurrences.
  [Check examples](../proofs/jit/CloverJIT/AllocationDifferential/TargetExamples.lean)
  independently of JSON decoding.
- [x] **7a.2** Decode the [allocation problem](../proofs/jit/README.md#allocation-problem-format-v1)
  into the concrete Lean target configuration and `LiveRangeScan`.
  Supply connections in packing order and derive one merge request per
  connection. Check target validity and scan well-formedness on input.
  Keep feasibility separate so tests can exercise blocked allocations.
- [x] Supply position frequencies as coalesced intervals and calculate
  [rank-zero eviction weight](../proofs/jit/CloverJIT/Allocation/Frequency.lean)
  from occurrences that benefit from registers and unweighted physical coverage. Check binary
  search at interval boundaries and exclude gaps from the denominator.
- [x] [Decode the same JSON](../tests/allocation_differential/format.cpp)
  directly into the production C++ target and
  scan types. Run packing, assignment and transfer derivation without a
  CFG or a templated test adapter. Compare transfers by position or
  `BlockEdgeId` before graph attachment.
- [x] **7b.1** [Inspect packing and the initial assignment](../proofs/jit/README.md#allocator-inspection-runner).
  Report ordered anchors, slice indices, transfer points, coverage, requirement
  summary, first incompatible index, splittability, eviction priority and location.
  Prove that the direct summary accepts exactly the locations satisfying all
  selected requirements. Check the CLI against the expected JSON fixture.
- [x] **7b.2** Apply [explicit fixture actions](../proofs/jit/README.md#explicit-allocation-actions)
  to the current assignment. Report acceptance and the assignment after
  each attempt. Continue from the unchanged state after a rejection.
- [x] **7b.3** Run the [reference strategy](../proofs/jit/README.md#reference-allocation)
  from the initial assignment. Report the final assignment, successful
  actions and complete or blocked outcome. Check that the serialized trace
  reproduces the assignment through the Lean fixture runner.
- [x] **7b.4a** Prove the [fixture frame layout](../proofs/jit/README.md#allocator-fixture-frame-layout)
  satisfies `FrameLayoutLaws` for legal placements using eight-byte spill
  slots. Reserve one eight-byte stride per index above all fixed cells.
- [x] **7b.4b** [Publish automatically](../proofs/jit/README.md#automatic-publication)
  after explicit actions or reference allocation. Check completeness and
  `EightByteSpills`, then establish `AgreesWithScan` before serializing the
  occurrence locations and parallel transfers. Preserve the assignment if
  the fixture layout cannot support its spill widths.
- [x] **7c.1** Identify and order packed bundles by their first occurrence
  anchor in the [fixture format](../proofs/jit/README.md#explicit-allocation-actions).
  Prove the keys are unique and sorting preserves packing correctness.
- [x] **7c.2** Store [shared allocator fixtures](../proofs/jit/README.md#shared-allocator-fixtures)
  and expected observations as JSON. Check packing order, repeated splits,
  eviction and retry, spill reuse, blocked allocation and decoding failures
  through the Lean CLI.

### Compare allocation mechanisms

Give both test runners the same problem and ordered fixture actions. Each
runner packs the problem, constructs its own initial assignment and applies
the actions directly. Keep all serialization and observation in the runners.
The production allocator needs no tracing hooks.

- [x] Compare one acceptance bit per attempt and one final assignment.
  A rejected action leaves the state unchanged and execution continues.
  Compare active slices in partition order within each bundle, matching
  bundles by first anchor. Omit retired IDs and intermediate snapshots.
  With no actions, the final state is the initial assignment.
- [x] For complete assignments, include the published register allocation in
  the final comparison. Compare locations by
  anchor and typed parallel transfers by position or `BlockEdgeId` before
  graph attachment. Preserve phase order and ignore move order within a
  parallel set. Normalize spill locations using the mapping from 8f.4b.
  Use eight-byte spills until the Lean fixture layout supports other widths.
When a comparison fails, rerun shorter action prefixes and save a
minimized problem and actions as a regression fixture. This is a manual
diagnostic procedure. The comparison runner does not shrink failures.

### Explore allocation paths to improve heuristics

When C++ generates expensive code, export just the allocation problem.
Use Lean to find out whether different legal choices could have reduced
the cost. The trace stays in Lean for inspection.

- [x] [Serialize the target and scan](../tests/allocation_differential/export.cpp)
  with ordered connections, position frequencies and register preferences.
  The [scanner comparison](../tests/allocation_differential/test_scanner.py)
  consumes these fixtures directly.

Hold packing and the eviction weight function fixed throughout the search.

- [x] **7d.1** [Enumerate legal cuts](../proofs/jit/CloverJIT/Allocation/LegalCuts.lean)
  for a selected slice. Prove membership equivalent to `LegalCut` and rule
  out duplicates. Keep `findCut` for the reference strategy.
- [x] **7d.2** [Enumerate permitted placements](../proofs/jit/CloverJIT/Allocation/LegalPlacements.lean)
  for a pending slice. Count physical accesses by storage identity. Try each
  distinct used spill ID of the right size and one fresh ID from `freshSlot`.
  Prove soundness, completeness and uniqueness by storage. `Place` enforces
  the same naming rule for all strategies and explicit actions.
- [x] **7d.3a** [Key assignments](../proofs/jit/CloverJIT/AllocationDifferential/AssignmentKey.lean)
  by the ordered slice lists of a fixed packing. Keep both indices, the
  incoming point and exact location, including spill IDs and fixed cell
  indices. Prove key equality equivalent to assignment equality and check
  insertion into the visited set.
- [x] **7d.3b.1** [Enumerate successors](../proofs/jit/CloverJIT/Allocation/Successors.lean)
  for every pending slice. Keep the selected ID, action and checked successor.
  Cover every permitted split and every canonical placement by storage identity.
- [x] **7d.3b.2** [Explore successors depth first](../proofs/jit/CloverJIT/AllocationDifferential/Search.lean)
  with a shared visited set. Score completed assignments independently of
  the path. Keep the first lowest-scoring result and its replayable trace.
  Count distinct states, completions, duplicates and dead ends. Report a
  limit only when a new state would exceed the budget.
- [x] **7d.4a** [Score materialized copies](../proofs/jit/CloverJIT/AllocationDifferential/Cost.lean).
  Publish each completion and lower each split and edge phase independently.
  Count moves, loads and stores at the split frequency or the lower of the
  edge endpoint frequencies. Default weights are 1, 4 and 4 respectively.
  The search scorer covers eight-byte bundles so all possible spills fit
  the fixture layout. Without graph attachment, the estimate misses any
  cancellation between block exit and edge phases.
- [x] **7d.4b** Use the same publication to count one emitter fixup per
  `SameAsInput` connection whose endpoints occupy different storage, and
  one penalty per stack-resident occurrence that benefits from a register.
  Multiply each by its execution frequency without dividing by coverage.
  Both weights default to 1 and can be tuned independently.
- [x] **7d.4c** Expose [bounded search](../proofs/jit/README.md#allocation-search)
  in the JSON runner. Report statistics, reference and best cost breakdowns,
  and the best replayable trace, assignment and publication.

Future performance work can use the search results to tune the C++
heuristics on a specific workload. Rerun the production strategy on the
original input and inspect the generated code to verify the improvement.
Evaluate changes to eviction weights separately because they change
which steps are permitted.

## 8. C++ mechanisms and strategy

- [x] **8a.1** Store signed 32-bit byte displacements in `StackLocation`.
  Keep interpreter indices in frame slots and preserve the two-word instruction
  encoding. Check spill displacement bounds, transition alignment and partial
  overlap in [materializer fixture format v3](../proofs/jit/materializer-differential-format.md).
  Allocator fixtures keep version 1 and use the same displacement bounds.
- [x] **8a.2** Add `GPR64Tagged` to [allocation types](../src/jit/allocation_type.h)
  and share register class definitions with the [C++ target](../src/jit/allocation_target.h).
  Check fixed registers, scratch exclusion, storage identity and typed copies.
- [x] **8a.3** Define the [C++ allocation problem](../src/jit/regalloc/problem.h)
  with `InstructionId` and `BlockEdgeId`. Derive both anchors from each
  connection. Check well-formedness and feasibility independently.
  Check that two arms targeting the same block remain distinguishable.
  Derive fixed cells from occurrences and check that distinct extents are disjoint.
- [x] **8a.4a** Decode shared allocation problems in
  [C++](../tests/allocation_differential/format.cpp). Check unsigned 32-bit
  instruction and edge IDs in both decoders. Keep indices and positions
  unsigned 64-bit. Accept well-formed problems even when infeasible.
- [x] **8a.4b** Compare [C++ scan validation with Lean](../proofs/jit/README.md#differential-scan-validation-and-packing)
  on shared fixtures and targeted mutations in Debug CI
  before adding packing and assignment actions. Distinguish rejection,
  well-formed but infeasible input and feasible input.

### 8b. Bundle packing

- [x] **8b.1** [Promote live ranges](../src/jit/regalloc/packing.cpp).
  Assign dense range IDs in scan order and cache each physical interval
  once in a separate table indexed by `LiveRangeId`. Start each temporary
  bundle with one ID in an `absl::InlinedVector<LiveRangeId, 1>`. Test an
  empty scan, definitions without uses, repeated uses and Early and Late
  endpoints.
- [x] **8b.2** Store the owner alongside the cached interval in `PackingRange`.
  Use typed range and bundle accessors. Resolve fixture anchors to range
  IDs and occurrence indices, deriving connection kind from the source
  anchor. Check bounds, roles and timing, including a reused operand
  followed by another use. Keep Lean and the JSON format unchanged.
- [x] **8b.3** [Merge sorted vectors](jit-register-allocation.md#merging-bundles)
  of range IDs. Append or prepend physically separated vectors directly. Otherwise
  check for overlap while merging into reusable scratch storage. Test
  touching intervals, interleaved ranges and a late conflict that leaves
  both input vectors intact.
- [x] **8b.4** [Process connections](../src/jit/regalloc/packing.cpp) in
  supplied order. Skip same-owner requests. Keep the larger bundle's ID,
  favoring the source on ties. Update only the retired bundle's owners on
  success. Test both physical orders, repeated requests and competing
  merges. Keep all connections unchanged.
- [x] **8b.5** [Finalize bundles](jit-register-allocation.md#finalizing-bundles).
  Compact surviving slots from `PackingBundleId` to `BundleId` and flatten
  each surviving vector once. Record the final bundle ID and
  starting index of every range, then translate connection endpoints
  during finalization. Verify that each endpoint still denotes the same anchor, including
  pairs now in one bundle. Discard temporary packing state.
- [x] **8b.6** Compare allocation types and ordered anchors with Lean,
  ordering finished bundles by first anchor for comparison. Verify both
  translated endpoints against the scan in the C++ runner. Check competing
  request orders, merges into gaps and [output mutations](../tests/allocation_differential/test_packing.py).

### 8c. Immutable bundle tables

- [x] **8c.1** Build [physical coverage](jit-register-allocation.md#clipping-bundle-coverage)
  and a 32-bit interval index per occurrence during finalization. Keep
  touching intervals distinct and compare coverage with Lean's initial slices.
- [x] **8c.2** Group the occurrence indices and optional split points in
  [`SliceBounds`](../src/jit/regalloc/slice_bounds.h). Compute physical
  endpoints and clip immutable bundle coverage from these bounds.
  For an empty slice `[k, k)`, derive the interval from occurrence `k`.
  Compare clipped intervals with a direct scan in
  [slice coverage tests](../tests/test_jit_slice_coverage.cpp).
- [x] **8c.3** Precompute [cumulative gaps](jit-register-allocation.md#constant-time-coverage-length-and-register-benefit)
  per interval. Check constant-time `SliceCoverage::length` against the
  sum of interval lengths from a direct scan.
- [x] **8c.4** Build frequency-weighted register benefit prefix sums during
  finalization. Cache the current frequency interval per bundle and compare
  constant-time slice queries with direct scans.
- [x] **8c.5** Construct [`nextChange`](../src/jit/regalloc/requirements.cpp)
  in one backwards pass using the target's register pool. Compare every
  entry with a [forward scan](../tests/test_jit_allocation_requirements.cpp).
- [x] **8c.6** Follow [`nextChange` links](jit-register-allocation.md#constant-time-requirement-queries)
  directly to find the requirement summary or first incompatible occurrence.
  Compare every subrange of the four-occurrence test sequences with a direct scan.
- [x] **8c.7** Compare accelerated queries with direct scans. Check coverage,
  length, benefit and requirements together for [repeated uses at one split
  point and consecutive empty slices](../tests/test_jit_slice_coverage.cpp).
  Each partition queries one immutable bundle through its slice bounds.

### 8d. Initial slices

- [x] **8d.1** Implement [`find_cut`](../src/jit/regalloc/split.cpp) following
  [Lean's fallback cut](../proofs/jit/CloverJIT/Allocation/Splittability.lean).
  [Test](../tests/test_jit_allocation_split.cpp) interior cuts, empty slices,
  singleton definitions and singleton uses.
- [x] **8d.2** Calculate [eviction priority](../src/jit/regalloc/priority.cpp)
  from the bounds, splittability and immutable bundle tables. [Test](../tests/test_jit_allocation_priority.cpp)
  all four ranks, ordering, gap exclusion, rounding and saturation.
- [x] **8d.3** Construct [`AllocationState`](../src/jit/regalloc/allocation_state.h)
  with one unassigned `Slice` per `BundlePartition`. Keep physical locations
  in `slice_assignments`. [Test](../tests/test_jit_allocation_state.cpp)
  initial bounds, cached properties and stable IDs across vector growth.
- [x] **8d.4** Compare the [complete initial allocation state](../tests/allocation_differential/compare.py)
  with Lean, resolving fixed stack cells by byte offset and width.
  [Mutate each slice field](../tests/allocation_differential/test_packing.py)
  to check that the comparison detects mismatches.

### 8e. Splitting

- [x] **8e.1** Check arbitrary cuts with [`legal_cut`](../src/jit/regalloc/split.cpp)
  using the index and timing rules in [Lean's `LegalCut`](../proofs/jit/CloverJIT/Allocation/Split.lean).
  [Enumerate candidates](../tests/test_jit_allocation_split.cpp) on small
  slices and check that `find_cut` returns a legal cut exactly when one exists.
- [x] **8e.2** Derive [both children's bounds](jit-register-allocation.md#updating-split-points)
  from the parent and cut alone. Check cached outgoing points against
  adjacency, including repeated incoming and outgoing boundaries.
- [x] **8e.3** Separate [`can_split` and `split`](../src/jit/regalloc/split.cpp).
  [Locate the parent by binary search](jit-register-allocation.md#locating-a-parent-for-splitting)
  on `(begin_idx, incoming)`. Append both children and replace the active,
  unassigned parent in the partition. Retired IDs remain readable.
- [x] **8e.4** Find the [owning slice](../src/jit/regalloc/allocation_state.cpp) by [binary search on exclusive ends](jit-register-allocation.md#looking-up-an-occurrence-during-assignment).
  Check consecutive empty slices against a linear scan.
- [x] **8e.5** [Compare split actions](#compare-allocation-mechanisms).
  - [x] **8e.5a** Add `--compact` to the [Lean runner](../proofs/jit/CloverJIT/AllocationDifferential/Runner.lean).
    Reuse the action loop and serialize acceptance bits and the final
    assignment without intermediate snapshots. Preserve inspection mode.
  - [x] **8e.5b** Decode split fixtures in the [C++ runner](../tests/allocation_differential/main.cpp).
    Resolve the first anchor to a bundle and the current partition index to
    a slice ID. Call `can_split` before `split`. Report the same compact result.
  - [x] **8e.5c** Extend the [comparator](../tests/allocation_differential/compare.py)
    to check acceptance and final partitions. [Batch candidate cuts](../tests/allocation_differential/test_splits.py)
    on independent bundles. Cover independent definitions,
    repeated points, empty slices, invalid cuts followed by valid cuts,
    changing partition indices and different bundle orders.

### 8f. Location eligibility and spill storage

- [x] **8f.1** Check [location eligibility](../src/jit/regalloc/requirements.cpp)
  using the cached requirement summary.
  Compare with the individual occurrences, including incompatible summaries,
  fixed stack cells and registers outside the allocatable pool.
- [x] **8f.2** Supply the [spill-region boundary](../src/jit/regalloc/spill_region.h)
  before assignment. Allocate aligned, downward-growing physical offsets
  for fresh slots. On overflow leave the boundary unchanged. The caller
  computes the extent from the initial and final boundaries.
- [x] **8f.3** [Store offsets by access width](../src/jit/regalloc/spill_region.h).
  Enumerate matching candidates with `count(type)` and `slot(type, index)`
  for `accepts`. Construct physical locations on demand without growing the frame.
- [x] **8f.4a** Restrict Lean `Place` to existing slots or the next index
  within the requested size class. Prove freshness and placement enumeration
  completeness without an extra naming assumption.
- [x] **8f.4b** [Test C++ frame layout](../tests/test_jit_allocation_state.cpp)
  against the laws for
  [Lean's logical slots](jit-register-allocation.md#spill-slot-frame-layout).
  Check alignment, separation from fixed storage and stable offsets across
  allocation types. Verify that physical interference coincides with equality
  of the logical width and index after each allocation.

### 8g. Occupancy and conflict enumeration

- [x] **8g.1** Give each physical location a [sorted occupancy vector](jit-register-allocation.md#occupancy-by-physical-location)
  of clipped intervals and owning slice IDs. [Index registers directly](../src/jit/regalloc/occupancy.h)
  by class and number and stack cells by byte offset. Placement updates
  the vectors in 8h.
- [x] **8g.2** Implement a [resumable overlap iterator](../src/jit/regalloc/overlap.h)
  over clipped coverage and occupancy. Binary search the remaining occupancy
  across gaps. [Test](../tests/test_jit_allocation_overlap.cpp) touching
  intervals, clipping, exhaustion and independent resumption after a copy.
- [x] **8g.3** [Probe an eligible location](../src/jit/regalloc/overlap.h)
  for occupancy. Return a `FreePlacement` if free. Otherwise save the candidate
  location, first clipped intersection and remaining iterator in `ConflictProbe`.
- [x] **8g.4** [Deduplicate conflicting slices](jit-register-allocation.md#tracking-conflicting-slices)
  with one generation per decision. [Summarize each candidate](../src/jit/regalloc/allocation_state.cpp)
  by distinct owner count and maximum eviction priority. Test repeated hits,
  independent probe resumption, stamp growth and counter wrap.

The brute-force comparison originally planned for 8g.5 moves to 8h.4b
so the tests can populate occupancy through real placements and evictions.

### 8h. Placement and eviction

- [x] **8h.1** Check [eviction permission](../src/jit/regalloc/allocation_state.h)
  for an eligible candidate with conflicts. As in [Lean](../proofs/jit/CloverJIT/Allocation/Place.lean),
  all eligible locations permit eviction only when the maximum eviction
  priority of the victims is strictly below that of the incoming slice.
- [x] **8h.2** [Install conflict-free placements](../src/jit/regalloc/place.cpp).
  Save the first insertion index in `FreePlacement` during the probe. Append
  directly at the end. For interior insertions, insert a single interval
  directly or merge into scratch storage, preserving occupants in the gaps.

### 8i.1. Pending queue before eviction

- [x] **8i.1** Add the [pending queue](../src/jit/regalloc/allocation_state.h)
  to `AllocationState` and implement
  [slice selection](jit-register-allocation.md#slice-selection)
  independently of eviction priority. Cache each slice's immutable allocation
  priority alongside its ID in the heap. Enqueue initial slices. Placement
  removes the selected slice and splitting replaces it with both children.
  Support explicit fixture actions that select a different pending slice.
  Between decisions, each active unassigned slice appears exactly once.

### 8h.3–8h.5. Eviction and verification

- [x] **8h.3** Share the [sorted merge](../src/jit/regalloc/place.cpp)
  between conflict-free placement and [eviction](jit-register-allocation.md#updating-occupancy-during-placement).
  Remove the incoming slice from the queue before requeueing each victim
  once. Remove all victim intervals, including those outside the incoming
  slice's coverage.
- [x] **8h.4a** [Reconstruct occupancy](../tests/jit_allocation_reference.cpp)
  from active slices after each step. Derive intervals directly from occurrences
  and split points. Check disjointness, sorted occupancy, retired IDs and the
  pending queue's membership and selection order.
- [x] **8h.4b** [Generate legal allocation histories](../tests/jit_allocation_histories.cpp)
  with seeds 0–63 on six shared fixtures and two hand-built problems. Choose
  any pending slice and compare insertion indices, first conflicts, ordered
  intersections, distinct owners, maximum eviction priority and eviction
  permission with brute-force interference. Choose among legal placements
  and cuts, then run the 8h.4a checks after each transition.
- [x] **8h.5a** Keep [`try_place`](../tests/allocation_differential/placement.cpp)
  in the test infrastructure. Resolve the current slice by bundle and
  partition index. Validate the requested location and use the production
  probe and placement paths. Check that rejection preserves assignments,
  partitions, occupancy, pending work and frame extent.
- [x] **8h.5b** Resolve bundle anchors and typed locations after packing.
  Execute mixed `Place` and `Split` actions in the [C++ runner](../tests/allocation_differential/main.cpp)
  using current partition indices. Report acceptance for every action and
  logical spill indices in the final assignment.
- [x] **8h.5c** Extend [mechanism comparisons](#compare-allocation-mechanisms)
  to [mixed actions](../tests/allocation_differential/test_splits.py) covering
  eviction, rejection, retry and spill reuse. Check explicit expected decisions
  and compare the final C++ assignment against Lean. Identify fixed cells by
  offset and width and spill slots by size class and logical index.

### 8i.2–8i.10. Allocation strategy

- [x] **8i.2a** Attach execution frequencies to connections. Stable-sort
  the scan's connections in place for production [merge order](jit-register-allocation.md#merge-order).
  Derive frequencies from position intervals in the differential decoder
  and preserve fixture order. Carry frequencies through finalization.
- [x] **8i.2b** Build a flat [incident connection index](jit-register-allocation.md#finalizing-bundles)
  per bundle. Store the opposite endpoint and frequency at both ends in
  place of a separate packed connection vector. Check both directions
  against the scan and test contiguous queries over occurrence ranges.
- [x] **8i.2c** [Accumulate placement preferences](../src/jit/regalloc/preferences.cpp)
  from split points, block edges and reused operands. Rebuild one inline
  vector of location benefits from current assignments on each decision.
  [Test](../tests/test_jit_allocation_preferences.cpp) repeated receivers,
  empty slices, internal connections, eviction and reassignment.
- [x] **8i.3a** [Order register probes](jit-register-allocation.md#register-probe-order).
  Sort only positive preferences. Use the target preservation set and current
  occupancy to group the rest. Rotate ties independently with one shared
  `uint64_t` decision counter.
- [x] **8i.3b** [Order existing spill slots](jit-register-allocation.md#spill-slot-selection)
  alongside registers for deferred slices. Sort positive preferences together
  and visit remaining slots lazily before unused callee-saved registers.
  Leave fresh allocation to the caller after exhaustion.
- [x] **8i.3c** [Probe in order](../src/jit/regalloc/placement_search.cpp), return the first free placement and retain
  failed probes for eviction and pressure-driven splitting where needed.
- [x] **8i.4** Select eviction candidates by lowest maximum eviction priority,
  then fewest victims and probe order.
- [x] **8i.5** Decide whether to spill or split. Use unscaled benefit for
  zero-benefit decisions and test integer rounding and saturation boundaries.
- [x] **8i.6** [Split incompatible requirements](../src/jit/regalloc/split_strategy.h)
  at the longest compatible prefix and choose the latest legal transfer point.
- [x] **8i.7a** [Find the longest conflict-free prefix](../src/jit/regalloc/split_strategy.cpp)
  with one binary search. Compare against exhaustive legal cuts on small slices.
- [x] **8i.7b** Advance a shared occurrence cursor to the first legal cut
  whose right child starts at or after a requested position.
- [x] **8i.7c** Find the earliest available register by resuming the saved
  overlap iterators and advancing the shared cursor.
- [x] **8i.7d** Compose the pressure-driven searches with occurrence-count
  bisection and single-occurrence trimming as fallbacks.
- [x] **8i.8a** Estimate cut cost from the transfer and connections crossing
  the cut. Compare the smaller-child traversal against a full connection scan.
- [x] **8i.8b** Find alternative occurrence cuts at transitions to lower
  execution frequencies on either side of the baseline cut.
- [x] **8i.8c** Share earlier-entry refinement between compatible and
  conflict-free prefixes. Check register availability at later exits and
  favor balanced bisection on ties. Compare with exhaustive cuts on small inputs.
- [x] **8i.9** [Choose and apply assignment steps](../src/jit/regalloc/assignment.cpp).
  Discard borrowed probes between selection and mutation. Allocate fresh
  slots during application and distinguish frame overflow from a blocked
  slice. Start the rotation counter at
  zero and advance it once per decision. Report a blocked state only
  after ruling out permitted steps for the selected pending slice.
- [x] **8i.10a** Run the C++ strategy on shared fixtures with its own merge
  order and no scripted actions. Require completion on feasible inputs and
  check the blocked fixture. Verify assignments against individual occurrence
  requirements, register pools and spill sizes independently of slice summaries.
- [x] **8i.10b** Generate feasible scans from 64 fixed seeds. Reserve each
  register at most once per phase, then relax individual requirements.
  Check well-formedness and feasibility before packing. Require completion,
  an empty pending queue and independent validation of the final assignment.

## 9. Integrate and replace the existing allocator

Production compilation uses the replacement register allocator and
the [managed JIT frame](jit-register-allocation.md#managed-jit-frame)
with a compatible header and only spills below FP.

### 9a. Graph numbering and scanner inputs

- [x] **9a.1** Share [graph numbering](../src/jit/regalloc/numbering.h)
  between scanning and publication. Accept visitors returning `void` or
  `Result<void, Error>` and propagate the first failure.
  Test parameter definitions, first instructions, terminators, block exits
  and edge arguments, including a block containing only a terminator.
- [x] **9a.2** Build [coalesced frequency intervals](../src/jit/regalloc/frequency.h)
  from block loop depths.
- [x] **9a.2b** Annotate [Core blocks](../src/jit/core_bytecode_translator.cpp)
  in reverse bytecode order, counting each loop header once even when
  short-circuit conditions produce multiple backedges.
- [x] **9a.3** Store the [allocation target](../src/jit/allocation_target.h)
  in the backend constraints. Share register order, preservation sets and
  scratch exclusions between both allocators and the materializer.
- [x] **9a.4** Map [value representations to allocation types](../src/jit/allocation_constraints.cpp).
  Distinguish tagged values, raw pointers and unboxed floats.

### 9b. Replacement live-range scanner

- [x] **9b.1** Adapt the [live-range scanner](../src/jit/regalloc/live_range_scanner.cpp).
  Build ranges directly with block-local value lookup and range-owned
  occurrences. Record parameter and edge argument endpoints as
  `LiveRangeOccurrence` when appending each occurrence. Keep the target
  parameter ID with each argument until all blocks have been scanned.
- [x] **9b.2** Scan definitions and uses, including Late recovery reads.
  Visit Early operands before Late operands so repeated uses append in
  position order and retain their indices. Map forwarding results to
  operand zero’s range without adding a result occurrence.
- [x] **9b.3** Apply ABI entry locations for the header, arguments and
  accumulator. Normalize fixed operand copies, temporaries and clobbers
  into occurrence requirements. Omit separate constraint tables.
- [x] **9b.4** Keep the reused input Early and the other inputs and
  result Late. Record the `SameAsInput` connection from the selected
  operand occurrence to the result using range IDs and occurrence indices.
- [x] **9b.5** Match the recorded argument and parameter endpoints by
  parameter ID after the single numbered traversal. Build connections
  without revisiting instructions or searching occurrence lists. Retain
  `BlockEdgeId` in the argument anchor. Return the completed scan and
  frequency intervals from `scan_live_ranges`, discarding temporary records.
- [x] **9b.6** Derive register benefit from each occurrence's requirement.
  Only `AnyLocation` carries a preference. Discard it in slice summaries.
  Use the lower block frequency for an edge and the instruction's block
  frequency for a reused operand.
- [x] **9b.7a** Check representative AArch64 scans for well-formedness
  and feasibility. Compare occurrence anchors and their supplying definitions
  against MachineSSA. Check connections against incoming block edges and
  destructive input constraints independently of scan order.
- [x] **9b.7b** Export scanned problems to the differential JSON format
  in test code, including referenced fixed cells and connection anchors.
  The caller orders connections for packing before serialization. Round-trip
  the representative scans through the C++ decoder.
- [x] **9b.7c** Compare exported problems with Lean through packing and
  initial assignment. Require the reference strategy to complete.

### 9c. Driver and spill allocation

- [x] **9c.1** Test the zero spill boundary independently of
  `BytecodeStateOrder`. Verify zero extent without spills, offsets −8
  and −16 for the first two eight-byte slots, disjointness from every
  header cell and reuse without growing the frame.
- [x] **9c.2** Connect scanning, packing and assignment in
  [`assign_registers`](../src/jit/regalloc/allocator.cpp). Order connections before
  packing and start spills at zero. Use ordinary splits and spills across
  supported calls. Keep the packed problem and completed state together in
  the internal `AssignedProblem`. Map `AssignmentStatus::Blocked` to
  `UnsatisfiableRegisterConstraints` at the driver boundary.
- [x] **9c.3** Derive the below-FP extent in bytes as `-int64_t(final_boundary)`.
  Report the extent in `Value` slots, including alignment padding. Test
  conversion at `INT32_MIN`. An unrepresentable spill offset produces
  `FrameOffsetOverflow` in the replacement driver.
- [x] **9c.4** Check [spill regressions](../tests/test_jit_allocation_scanner.cpp)
  without interpreter state metadata. Verify spill coverage for an unboxed
  float across `BoxF64` and for both an unrelated tagged value and an Early
  argument across a trusted call.

### 9d. Publication

- [x] **9d.1** [Publish occurrence locations](../src/jit/regalloc/publication.cpp)
  from the active partitions. Check each anchor against its owning slice
  and each bundle's allocation type, including `GPR64Tagged`, against the scan.
- [x] **9d.2** Publish occurrence assignments and split transfers in one
  traversal of the ordered partitions. Handle empty slices and repeated
  receivers. Omit identities and group transfers across bundles by position.
- [x] **9d.3** Recover each edge binding once from its argument's incident
  entry, independently of packing and subsequent splits.
- [x] **9d.4** Verify identity elimination and parallel sets for both
  split and edge transfers.
- [x] **9d.5a.1** Query the [materializer schedule](../src/jit/transfer_schedule.h)
  by original `BlockId`, `InstructionId` and `BlockEdgeId`. Convert the old
  register allocator's pointer-based transfer points during publication.
- [x] **9d.5a.2** Rename the existing schedule to
  [`RegisterTransferSchedule`](../src/jit/register_transfer_schedule.h) for reuse
  by both register allocators.
- [x] **9d.5b** Reuse 9a.1 to attach split transfers to instruction and
  block exit IDs. Move the edge map into the schedule with its existing
  edge IDs.
- [x] **9d.5c** Have the [public driver](../src/jit/regalloc/allocator.h)
  invoke publication directly and return only
  the occurrence map, parallel transfer schedule and frame extent. Test a
  concrete CFG.
- **9d.6** [Compare complete publications](#compare-allocation-mechanisms)
  against Lean for fixture sequences and problems from the new scanner.
  - [x] **9d.6a** Route Lean compact mode through `finish` to publish complete
    results and report fixture layout errors.
  - [x] **9d.6b** Serialize C++ publication before graph attachment. Reuse the
    typed location encoding with spill indices following the fixed cells.
  - [x] **9d.6c** Compare typed occurrence locations and parallel transfer sets.
  - [x] **9d.6d** Replay Lean reference actions on scanner exports in both runners.
    Require every action to succeed and compare final partitions and publications.

### 9e. Materialization and emission

- [x] **9e.1** Connect publication to the materializer. Discard the transfer
  schedule after materialization. Return the session-owned graph, owning
  `EffectiveAssignments` and spill extent together in `RegisterAllocatedCFG`.
- **9e.2** Adapt the emitter, printer and verifier.
  - [x] **9e.2a** Publish both pipelines into the same occurrence map.
    Share one owning `EffectiveAssignments` for `input`, `result` and `temporary`
    lookups. Retain the legacy fixed-copy phase until switchover.
  - [x] **9e.2b** Switch the direct AArch64 execution and transition tests to
    `regalloc::allocate_and_materialize`. Check branch operands, temporaries,
    fixed call operands, spill reuse and side-exit recovery. Keep production
    compilation on the legacy driver until 9g.1.
  - [x] **9e.2c** Annotate only ordinary definitions with physical locations.
    Keep forwarding guards' SSA names and annotate their input occurrences.
  - [x] **9e.2d** Assert `well_formed` on successful scans in Debug builds.
    In scanner tests, verify complete transfer sequences after graph attachment,
    including entry followed by the first instruction's transfers and exit
    followed by each outgoing edge's transfers.

### 9f. Recovery and end-to-end regression testing

- [x] **9f.1** Test [overlapping recovery](jit-register-allocation.md#reusing-the-frame-on-a-side-exit)
  with swaps, repeated sources, register inputs and boxed F64 spills.
  Check the accumulator, header, locals, temporaries and continuation cleanup.
- [x] **9f.2a** Define `jit_frame_fits` for overlapping frames using the larger
  of the full interpreter recovery extent and the JIT spill extent. Test
  exact and insufficient capacity for both orderings and equal extents.
- [x] **9f.2b** Document [frame visibility at safepoints](jit-register-allocation.md#frame-visibility-at-safepoints).
  Compiled code and the transition executor defer pending requests until
  the callee has returned or interpreter state has been restored. Existing
  [transition tests](../tests/test_aarch64_execution.cpp) cover both paths.
- [x] **9f.3** Run the Debug suite, Lean checks and differential tests for
  register allocation and materialization, including 100 generated cases
  with seed 4200. Before switchover, direct MachineSSA execution tests
  exercised the replacement and Python-to-native tests used the legacy driver.

### 9g. Production switchover and cleanup

- [x] **9g.1** Switch [production compilation](../src/jit/aarch64_backend.cpp)
  to `regalloc::allocate_and_materialize` and use `jit_frame_fits` in
  `published_jit_entry`. Verify native execution with a spill at FP − 8
  even when the interpreter has many locals. Keep Python calls outside
  compiled code.
- [x] **9g.2.1** Extract [`RegisterAllocationError`](../src/jit/register_allocation_error.h)
  and [`RegisterTransferSchedule`](../src/jit/register_transfer_schedule.h)
  from the legacy headers. Move [`verify_transfer_sequence`](../tests/jit_transfer_verifier.cpp) to test support
  and build the legacy driver and its verifier only for tests.
- [x] **9g.2.2a** Port the [integration regressions](../tests/test_jit_allocation_integration.cpp)
  for pointer loads, rebuilt branch lookups, distinct recovery bindings,
  forwarding across splits and stack-resident recovery. Switch the trusted
  handler and F64 boxing constraint tests to the replacement scanner.
- [x] **9g.2.2b** Remove the legacy scanner, pre-splitting, register allocator,
  spill carriers, verifier, publication paths and superseded tests. Remove
  `RequiresSplittingOrSpilling` and other unused errors from the enum and
  JIT dump diagnostics.
- [x] **9g.2.3** Store one `ParallelTransfer` per populated schedule point.
  Remove fixed operand copy phases and block-entry storage. Keep `entry()`
  returning an empty sequence for the materializer.
- [x] **9g.2.4** Remove `CallLocalSpillPolicy` and keep native call detection
  local to [AArch64 link-register preservation](../src/jit/aarch64_link_register_preservation.cpp).
- [x] **9g.2a** After retiring the legacy scanner, replace
  `FixedOperandCopy` with the existing `FixedLocation` requirement in the
  backend constraint API and its callers. Keep this cleanup in a separate
  commit.
- [x] **9g.3a** Verify the production baseline and reconcile milestone 7.
- [x] **9g.3b** Review implementation against plan, Lean and C++ correspondence,
  allocator correctness and VM safety independently.
- [ ] **9g.3c** Consolidate the register allocator and materializer documentation.
  - [x] **9g.3c.1** Make [JIT Register Allocation](jit-register-allocation.md)
    the canonical description of the production allocator and proof boundary.
  - [x] **9g.3c.2** Reconcile the materializer document with production and
    illustrate the allocator and materializer passes with a shared example.
  - [ ] **9g.3c.3** Check integration references across the JIT and Lean docs.
- [ ] **9g.3d** Preserve the verification record and outstanding work, then
  retire this plan and the [legacy ledger](jit-register-allocation-progress.md).

## Verification record

Verified revision `abb2993a8a4721afc739afc7a93f9e69d795351e` on AArch64.

| Check | Result |
|---|---|
| Debug, tiering off, `ninja -C build-debug all check` | 2,951 passed |
| Release, tiering on, `ninja -C build-release all check` | 2,927 passed, one skipped |
| Release including heavy tests, `ninja -C build-release check-all` | 3,013 passed, same skip |
| Lean, `lake build` and `lake build CloverJIT.Audit` in `proofs/jit` | 329 guarded axiom checks passed |
| Lean allocator and materializer format and runner suites, materializer CLI suite | All five passed |
| [Allocator differential suite](../tests/allocation_differential/) | 46 passed, including reference replay for 15 scanner fixtures |
| [Materializer differential suite](../tests/materializer_differential/) | 32 passed, plus 100 campaign comparisons at seed 4200 |

Release skips `SlabAllocatorDeathTest.RejectsInvalidStableSweepBitmap`
because it tests a Debug assertion. The Release counts overlap. Both
[generated register problems](../tests/test_jit_allocation_assignment.cpp)
and [allocation histories](../tests/jit_allocation_histories.cpp) use seeds
0 through 63.

For [Mandelbrot](../benchmark/mandelbrot.py), call `run(1)` 101 times
before `run(100)`. Both Release configurations and CPython returned
`252315`. With tiering enabled, the interpreter trace showed 99 entries
into `run` and no interpreted body for the final call. A control trace
of 102 calls to `run(1)` showed 102 interpreter entries with tiering off
and 99 with it on. The JIT dump produced AArch64 code for `run`.

The [audit](../proofs/jit/CloverJIT/Audit.lean) reports only `propext`,
`Quot.sound` and `Classical.choice` across its checks.
[`allocation_correct`](../proofs/jit/CloverJIT/Allocation/Correctness.lean)
uses only the first two. It covers permitted Lean strategies on well-formed,
feasible scans under the target and frame layout laws. Differential tests
compare the C++ and Lean mechanisms under common decisions. They do not
prove C++ equivalence or require identical heuristics.

Separate follow-up work includes the MachineSSA scanner fidelity proof,
per-backend instruction proofs, stack maps, compiled Python calls and return
adapters. Milestone 9 retains the supported call set and compatible header.
