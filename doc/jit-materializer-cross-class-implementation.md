# Width-aware JIT materialization implementation plan

[Design](jit-register-allocation-materialization.md) · [Design PR #323](https://github.com/runehol/clovervm/pull/323)

**Status** — Final verification passed at `e6bd52e3`. The remaining step is
standalone Lean CI in 6.6. Live-through interference moves to the allocator proof.
Each checkbox is a separately reviewable slice. Mark it complete after its
checks pass. Revisit the next slice against the actual proofs and interfaces
as they land.

## Scope and sequencing

Prove one mixed-type lowering algorithm in Lean, port it to C++, compare
the assembled CFGs, then switch production. Keep the current allocator’s
spill policy. Exercise touching lifetimes with explicit schedules so the
work does not depend on the replacement allocator.

- **Lean migrates in place.** Update existing modules, proofs and examples
  in dependency order within `CloverJIT`. Add modules for new responsibilities
  such as inference. Replace superseded claims as their modules migrate.
  Downstream modules may temporarily fail to build.
- **C++ switched in 6.3.** Production and the differential runner use
  the same mixed resolver. 6.5a removed the remaining per-class test path.
- Start differential and production coverage with GPR64 and SIMD64.
  Exercise GPR32 and SIMD128 in Lean. Defer wider backend support, partial
  stack overlap, new frame addressing and changes to allocation policy.
- From `proofs/jit`, build migrated modules and their examples by name,
  starting with `lake build CloverJIT.Transfer`. Record which downstream
  targets remain pending. Keep warnings fatal and retain the [default
  targets](../proofs/jit/lakefile.toml). Restore the full build and runner
  tests by the end of stage 4. Lean-only slices need no VM build.
- For C++ slices format touched sources, run focused tests and finish with
  `ninja -C build-debug all check`. Keep the full differential campaign
  as a separate gate. Record results against the revision tested.

## Stage 1 — Lean storage and execution

Use [CloverJIT](../proofs/jit/CloverJIT) and the [transfer model](jit-register-allocation-materialization.md#transfer-model).

- [x] **1.1 Typed accesses and storage.** Bundle the abstract
  `AllocationType` in `Target` with program register and stack accesses
  and storage projections. Define interference and the scratch contract.
  Instantiate a small AArch64 example. Check
  shared register identities across widths, equal stack extents across
  classes, partial overlap and forbidden scratch aliases.
  Verified `CloverJIT.Transfer` and `CloverJIT.TransferExamples`. Downstream
  modules, the audit and the runner await migration.
- [x] **1.2 Transfers and copies.** Define mixed parallel phases, sequences
  and typed moves, loads and stores. Require unique destinations by
  storage. Accept fan-out and identity assignments. Reject aliased
  destinations even when their allocation types differ.
  Verified `CloverJIT.Transfer` and `CloverJIT.TransferExamples`, including
  six checked type errors for invalid transfers and copies.
- [x] **1.3 Trace execution.** Project schedules and copies into one
  `Trace`. Prove `execute_eq_origin` for arbitrary values. Contrast a
  simultaneous swap with the same writes executed sequentially.
  Verified `CloverJIT.TransferEffect` and `CloverJIT.TransferEffectExamples`,
  including scratch origins and mixed-class stack replacement.
- [x] **1.4 Refinement.** Define read legality, consistency and `Refines`.
  Prove values, types, transitivity, prepend and continue. Check a suffix
  reading a live save and a wrong-width first read with identical origins.
  Verified `CloverJIT.Refinement` and `CloverJIT.RefinementExamples`,
  including the mixed-class load-before-store refinement.
- [x] **1.5 Continuations.** Prove scratch independence and `Refines.append`.
  Show why appending a read of incoming scratch would be unsound.
  Verified all six migrated modules. The examples reject dropping a save
  before a dependent restore and allow it before a self-contained continuation.

**Exit** — The semantics compare schedules and copies without a resolver,
an allocator solution or target instruction semantics.

## Stage 2 — Lean inference and sparse execution

Follow [checking refinement by inference](jit-register-allocation-materialization.md#checking-refinement-by-inference).

- [x] **2.1 Functional summary.** Implement forward origin and demand
  tracking. Prove inference decides consistency and yields the least
  incoming typing. Include conflicting discarded reads and simultaneous
  replacement of a slot by another type.
  Verified `CloverJIT.Inference` and `CloverJIT.InferenceExamples`,
  including conflicts within a phase and scratch demands in a suffix.
- [x] **2.2 Sparse origins.** Carry unique keys and absence of identities
  in `Origins`. Prove lookup after update and agreement with functional
  execution on every prefix. Two swaps restore the empty map but retain
  the input demands. Verified `CloverJIT.SparseOrigins` and
  `CloverJIT.SparseOriginsExamples`, including inference failures.
- [x] **2.3 Refinement consequences.** Prove the minimum-requirements
  characterization, scratch independence criterion, mention lemmas and
  program location containment. Derive storage compatibility for outputs.
  Verified `CloverJIT.InferenceProofs` and `CloverJIT.InferenceProofExamples`.
  Containment uses the input minimum typing and `Refines.types`.
- [x] **2.3a Program and scratch storage.** Define [`AnyStorage`](jit-register-allocation-materialization.md#storage-and-interference)
  as a sum of target-supplied program and scratch identities. Restrict
  scratch bindings to `ScratchStorage` and simplify scratch independence.
  Rebuilt all twelve migrated modules. The target examples reject physical
  aliases even across distinct constructors.
- [x] **2.4 Candidate reads.** Check reads under a fixed input typing
  using sparse origins. Prove agreement with `TraceReads`. Check ordinary
  refinement over the union of `.program` keys. Reject an uninitialized
  scratch read even when its result is overwritten.
  Verified `CloverJIT.Verification` and `CloverJIT.VerificationExamples`.
  `verifyRefinement_correct` proves acceptance exactly characterizes
  `Refines`, including rejection of inconsistent inputs.

**Exit** — A forward checker can compare hand-written traces independently
of the lowering algorithm.

## Stage 3 — Lean composition and resolution

Follow the [lowering algorithm](jit-register-allocation-materialization.md#lowering-transfers)
and [proof obligations](jit-register-allocation-materialization.md#proof-of-transfer-lowering).

- [x] **3.1 Composition.** Collect destination identities in first-write
  order, retain the last typed writer, trace sources backwards and omit
  identities. Check cancellation, alias metadata and a slot changing type twice.
  Verified `CloverJIT.Composition` and `CloverJIT.CompositionExamples`.
  All ten examples check exact assignments and `verifyRefinement`.
- [x] **3.2 Composition correctness.** Relate typed lookup to storage
  origins under a legal typing. Prove `compose_refines` and derive
  consistency of the normalized phase.
  Verified `CloverJIT.CompositionProofs` and all migrated modules.
  The slot that changes type twice exercises `Refines.consistent` in
  `CloverJIT.CompositionExamples`.
- [x] **3.3 Optimality.** Prove `compose_optimal`, exact requirements
  for normalized transfers and `compose_requirements`. Distinguish a
  discarded input read from an origin needed by multiple destinations.
  Verified all migrated modules. `NormalizedTransfer.optimal` gives both
  `compose_optimal` and `NormalizedTransfer.requirements_eq` constructively.
  `compose_requirements` uses classical choice through the noncomputable
  `optimalRequirements` specification.
- [x] **3.4a Initialization and selection.** Introduce typed pending
  sources and assignments. Initialize readiness by storage identity.
  Prove the initial invariants, reader agreement and stable priority selection.
  Verified [Pending](../proofs/jit/CloverJIT/Pending.lean) and
  [PendingExamples](../proofs/jit/CloverJIT/PendingExamples.lean).
  `select_spec` proves the first minimum wins.
- [x] **3.4b Substitution and readiness updates.** Redirect matching
  readers with typed saves and load reuse. Prove that only the consumed
  source's writer can become newly ready and that the update preserves
  destination order and uniqueness.
  Verified [Substitution](../proofs/jit/CloverJIT/Substitution.lean) and
  [SubstitutionExamples](../proofs/jit/CloverJIT/SubstitutionExamples.lean).
  `ReadersAgree.redirect` covers substitutions supplied by a reader.
  `remaining_readiness` proves the cached flags agree with a full scan.
- [x] **3.5 Cycle breaking.** Prove the no-ready counting argument.
  Save using the reader’s type. Exercise a mixed-width register swap and
  a mixed-class stack cycle needing a temporary while a save is live.
  Verified [Cycle](../proofs/jit/CloverJIT/Cycle.lean) and
  [CycleExamples](../proofs/jit/CloverJIT/CycleExamples.lean).
  Both swaps pass exact copy and refinement checks. The verifier rejects
  the stack swap when the temporary aliases the save.
- [x] **3.6a Executable step and pending semantics.** Project pending
  assignments with `ofPending`. Implement ready writes and cycle breaks.
  Use `emitReady` on a missing reader to keep the step total and prove
  this branch unreachable for valid inputs. Prove length, destination
  order, uniqueness, absence of identities and exact readiness.
  Verified [ResolverStep](../proofs/jit/CloverJIT/ResolverStep.lean),
  [ResolverInvariants](../proofs/jit/CloverJIT/ResolverInvariants.lean)
  and [ResolverStepExamples](../proofs/jit/CloverJIT/ResolverStepExamples.lean).
  The cycle examples now use `step`.
- [x] **3.6b Copy semantics and surviving reads.** Prove the selected
  assignment receives its value and each surviving reader retains its
  origin. Cover load reuse, fan-out, cycle saves and stack temporaries.
  Verified [ResolverProofs](../proofs/jit/CloverJIT/ResolverProofs.lean)
  and all migrated modules. `step_program_origin` covers the selected
  write and untouched program storage. `step_survivor_origins` preserves
  the ordered list of surviving types, destinations and incoming origins.
- [x] **3.6c Step refinement.** Prove read legality for every admissible
  typing. Combine it with effect equality to prove `step_refines` and
  full preservation of `ValidPending`.
  Verified `step_refines` and `step_preserves_valid` in
  [ResolverProofs](../proofs/jit/CloverJIT/ResolverProofs.lean).
  The stack swap chains two steps with `Refines.continue`, carrying a
  live SIMD save into the second step.
- [x] **3.7 Total resolution.** Recurse on pending length. Prove
  `resolve_refines` using `Refines.continue`. Prove the emitted program
  destinations are a permutation of the pending destinations and derive
  per-location write counts.
  Verified [Resolver](../proofs/jit/CloverJIT/Resolver.lean),
  [ResolverProofs](../proofs/jit/CloverJIT/ResolverProofs.lean) and
  [ResolverExamples](../proofs/jit/CloverJIT/ResolverExamples.lean).
  `resolvePending_writes` requires no validity hypothesis.
- [x] **3.8 Complete sequences.** Derive joint correctness, optimality
  and minimal program writes. Prove independent lowering of partitions
  and show where it retains unnecessary reads or copies.
  Verified [SequenceProofs](../proofs/jit/CloverJIT/SequenceProofs.lean)
  and [SequenceExamples](../proofs/jit/CloverJIT/SequenceExamples.lean).
  Joint lowering refines every partition between phases. The opposing
  stack dependencies reject either class order within a phase. All
  modules through Stage 3 build.

**Exit** — The algorithm and its proofs cover opposing cross-class dependencies
and cycles without partitioning the sequence by register class.

## Stage 4 — Lean verification and CFG assembly

- [x] **4.1 Joint checker.** Implement the [three checks](jit-register-allocation-materialization.md#checking-joint-lowering-for-optimality)
  using the sparse input map, fresh output origins and one program write
  counter. Count only `.program` destinations. Test each rejection
  independently, including a redundant load into scratch and a duplicate
  program write. Verified [JointVerification](../proofs/jit/CloverJIT/JointVerification.lean)
  and [JointVerificationExamples](../proofs/jit/CloverJIT/JointVerificationExamples.lean).
  Lean reuses `checkReads` and counts writes in a separate traversal.
- [x] **4.2a Input requirements.** Prove `correct_optimal_iff` and show
  that `requiredInputs` computes the minimum typing of the composed phase.
  Keep composition and resolution out of executable verification.
  Verified [JointVerificationProofs](../proofs/jit/CloverJIT/JointVerificationProofs.lean).
- [x] **4.2b Origin agreement and write counts.** Prove that matching
  changed origins and the total write count makes the program writes a
  permutation of the changed destinations. Derive the per-location counts.
  Verified both directions of `write_checks_iff` in
  [JointVerificationProofs](../proofs/jit/CloverJIT/JointVerificationProofs.lean).
- [x] **4.2c Joint verifier correctness.** Prove `verifyJoint_correct`,
  including rejection of inconsistent inputs, and `verifyJoint_lowerSequence`.
  Prove `verifyJoint_empty_iff` and `lowerSequence_empty_iff` for helper prediction.
  Verified all four in [JointVerificationProofs](../proofs/jit/CloverJIT/JointVerificationProofs.lean).
  For an identity effect, optimality admits the empty typing, which rules
  out even a first copy into scratch.
- [x] **4.3 Block scheduling.** Port the [block interface](jit-register-allocation-materialization.md#block-interface)
  and coverage proof. Validate complete positions, including entry plus
  before and exit plus each arm. Preserve repeated phases and arm order.
  Verified [coverage and validity](../proofs/jit/CloverJIT/BlockProofs.lean)
  against the original attachments. [Block examples](../proofs/jit/CloverJIT/BlockExamples.lean)
  cover cross-attachment conflicts, partial overlap and independent arms.
  The C++ projection retains repeated SSA arguments.
- [x] **4.4 Block refinement.** Lift sequence results through the block
  map. Derive description equality, instruction preservation and location
  containment. Test terminal-only blocks and equal targets with different moves.
  Verified [block refinement](../proofs/jit/CloverJIT/BlockProofs.lean) using
  `Option.Rel`, including transitivity and typing preservation. Instruction
  and terminator preservation hold unconditionally. [Block examples](../proofs/jit/CloverJIT/BlockExamples.lean)
  reject swapped arm transfers and a misplaced scratch load.
- [x] **4.5 Assembly.** Prove direct and helper routing and the
  [CFG lookup theorem](jit-register-allocation-materialization.md#cfg-theorem).
  Predict helpers from input map nonemptiness. Include a self-edge and
  cancellation on just one arm.
  Verified [routing, refinement and helper prediction](../proofs/jit/CloverJIT/AssemblyProofs.lean)
  through the emitted CFG lookups. [Assembly examples](../proofs/jit/CloverJIT/AssemblyExamples.lean)
  include a mixed-type helper and two arms with the same read requirements
  but different helper decisions.
- [x] **4.6 Audit.** Update [Audit.lean](../proofs/jit/CloverJIT/Audit.lean)
  in place and run `lake build CloverJIT.Audit`. Inspect dependencies and
  account for each retained, replaced or retired claim. The audit and
  `lake build CloverJIT` passed. See the [claim mapping](#proof-audit-migration).
- [x] **4.7a Version 2 target and decoder.** Instantiate the AArch64 target
  for the [revised notation](jit-register-allocation-materialization.md#aarch64-differential-notation).
  Reject version 1. Keep the original slot index alongside the resolved byte
  offset. Preserve mixed transfer order and check destination uniqueness by
  storage. Test typing and extent compatibility at complete scheduled positions.
  Verified the [decoder](../proofs/jit/CloverJIT/MaterializerDifferential/Format.lean)
  with [format tests](../proofs/jit/MaterializerFormatTests.lean), including
  alias identity, mixed-width cycles and cross-attachment conflicts.
- [x] **4.7b Version 2 serialization and runner.** Serialize the unified
  copy list in order. Pin Lean inputs and exact outputs for mixed cycles,
  aliased slots and width-sensitive scratch saves. Restore the CLI tests
  using version 2 inputs. Leave shared version 1 fixtures intact until 5.5.
  Run the [full standalone build](../proofs/jit/README.md#build) and all three
  [runner test executables](../proofs/jit/README.md#materializer-differential-runner).
  All passed with the [v2 fixtures](../proofs/jit/fixtures/). The CLI also
  rejects version 1 with a diagnostic and empty stdout.

**Exit** — The full Lean project builds again, including the proof audit
and runner. Complete the review below before starting Stage 5.

### Proof audit migration

The audit guards 82 claims individually. Of the previous 29, 23 keep their
names and exact axiom dependencies. These include destination uniqueness,
selection and pending invariants, cycle safety, sequence containment,
block coverage and mapping, instruction preservation, routing and CFG
closure. The migrated soundness statements use typed schedules and the
target scratch contract. The other six guards changed as follows.

| Previous guard | Coverage after migration |
|---|---|
| `mem_distinctDestinations` | Retire the general membership equivalence. A private lemma proves that a last writer implies membership for `composed_miss`. For consistent inputs, `mem_compose_iff` characterizes exactly the destinations retained after normalization. |
| `compose_correct` | `compose_effect` and `compose_refines` establish effect equality and legal reads for type-consistent inputs. |
| `compose_locations` | Apply `Refines.locations` to `compose_refines`. Containment now concerns program storage and requires type consistency. |
| `Resolver.readers_unchanged` | The private substitution lemma feeds `remaining_readiness`, which checks every surviving readiness flag. |
| `step_correct` | `step_refines` covers the emitted prefix and residual phase, including live scratch. |
| `lowerSequence_correct` | `lowerSequence_refines` gives effect equality and legal reads. Separate guards cover optimality, write counts and scratch independence. |

Eight guards use `Classical.choice` through the minimum-requirements
specification, the permutation/count equivalence or helper prediction.
The lowering and CFG refinement theorems use only `propext` and `Quot.sound`.

## Review gate before Stage 5

The review of `3fcdb2b0` found no incorrect lowering under the stated
assumptions. An independent execution check passed on 500 generated
positions, including 487 helpers. The cleanup below keeps the algorithm
and the v2 format unchanged.

- [x] **Correctness.** Challenge theorem statements, assumptions and
  coverage. Trace mixed-type cycles, scratch lifetimes and helper routing
  from input through the claims proved about the output.
- [x] **Plan adherence.** Compare the implementation with the design and
  completed slices. Reconcile deviations and identify obligations left
  to the allocator, adapters and emitter.
- [x] **Simplification.** Look for redundant definitions, duplicated
  proofs and opportunities to reuse more general lemmas.
- [x] **Structure.** Review module ownership, imports, names and proof
  organization. Revisit the placement of ordinary copy emission and
  `StepResult` in `Cycle`. Check that executable verification remains
  independent of composition and resolution.
- [x] **C++ readiness.** Check deterministic ordering, data structures,
  traversal costs and fixture coverage against the intended C++ port.
  Preserve first-destination order, last-writer metadata, reader-typed
  cycle saves and stable priority ties.

### 4.8 Review cleanup

- [x] **4.8a Shared lookup proofs.** In [TransferEffect](../proofs/jit/CloverJIT/TransferEffect.lean),
  prove that an unwritten location keeps its origin even if read, and
  that lookup returns the source of a phase member at its destination.
  Reuse these facts in inference, joint verification, composition and
  resolution. Preserve the existing public statements and audit guards.
  Verified `origin_of_not_written` and `TracePhase.lookup_of_mem` with
  the full build, unchanged audit and all three runner tests.
- [x] **4.8b Write counts.** Replaced the list inductions in `countWrites_eq`
  and `count_program` with standard list rewrites and `List.countP_congr`.
  The independent write counter and permutation argument are unchanged.
  The full build, audit and all three runner tests passed.
- [x] **4.8c Emptiness.** Moved `Correct`, `Optimal` and `MinimalWrites`
  into [SequenceProofs](../proofs/jit/CloverJIT/SequenceProofs.lean).
  Derived `verifyJoint_empty_iff` and `lowerSequence_empty_iff` independently
  from `correct_optimal_empty_iff`. The shared theorem and the lowering
  corollary now have audit guards excluding `Classical.choice`. The full
  build, audit and all three runner tests passed.
- [x] **4.8d Resolver ownership.** Move `PendingAssignment.emit`,
  `StepResult` and `breakCycle` from [Cycle](../proofs/jit/CloverJIT/Cycle.lean)
  to [ResolverStep](../proofs/jit/CloverJIT/ResolverStep.lean) beside
  `emitReady` and `step`. Keep reader discovery, save construction and
  cycle-specific proofs in `Cycle`. All three declarations moved unchanged.
  The full Lean build, audit and runner tests passed. The executable verifier
  still imports neither composition nor resolution, even transitively.
- [x] **4.8e Proof documentation.** Rewrite the [Lean guide](../proofs/jit/README.md)
  around the current modules, hypotheses and verifier entry points.
  Align the [design](jit-register-allocation-materialization.md#optimality-of-joint-lowering)
  with the direct `NormalizedTransfer.optimal` proof and document scratch
  reservation. The fixture target stays symbolic. The decoder checks
  explicit operands and the allocator reserves scratch across the entire
  program, including untouched live values. Refresh the
  [verification record](jit-register-allocation-materialization.md#verification-record)
  with the final audit and Lean results, separating them from the
  historical per-class C++ campaign.
- [x] **Close the review.** No Lean blockers remain at `2847a50e`.
  A clean standalone build passed all 77 jobs, the audit guarded 82
  distinct claims and all three runner suites passed. The example,
  mixed-cycle and widths fixtures matched their expected v2 CFGs.
  The executable verifier still imports neither composition nor resolution.
  Stage 5.1 checks physical scratch reservation. Cross-language comparisons
  resume in 5.5 with the v2 adapters. The allocator proof will cover
  live-through values that the symbolic fixtures cannot observe.

## Stage 5 — C++ core and differential comparison

- [x] **5.1 Target and storage.** [Allocation types](../src/jit/allocation_type.h)
  select the existing validated scratch pair by class across widths.
  [Storage](../src/jit/transfer_storage.h) uses register identity or byte
  extent while preserving stack kind and offset on the original access.
  [Tests](../tests/test_jit_allocation_type.cpp) cover aliases, overlap,
  offset limits and invalid scratch bindings without transfer operands.
  All 11 focused tests and `ninja -C build-debug all check` passed.
- [x] **5.2 Composition.** The [mixed composer](../src/jit/materializer_composition.cpp)
  initially ran alongside per-class composition.
  A forward scan by storage key keeps each destination's first position
  and last writer's type and access. Typed backward lookup traces sources
  through the original phases before dropping identities.
  [Tests](../tests/test_jit_materializer_composition.cpp) compare exact
  metadata and independently execute each phase from a snapshot.
  All 20 focused tests and `ninja -C build-debug all check` passed.
- [x] **5.3 Resolution.** The [mixed resolver](../src/jit/materializer_resolver.cpp)
  shares [copy operations](../src/jit/transfer_copy.h) with the existing
  resolver. One pending list uses stable priorities, typed substitutions
  and reader-typed cycle saves. Debug builds recompute readiness after
  every step. All 41 focused tests and `ninja -C build-debug all check`
  passed. The Lean runner matched the expected copies for all ten
  [directed scenarios](../tests/test_jit_materializer_resolver.cpp)
  transcribed by hand. Automated comparison resumes in 5.5.
- [x] **5.4 CFG projection.** The [shared builder](../src/jit/cfg_materializer.h)
  accepts either schedule. Mixed copies retain resolver order and bind
  scratch by allocation type. Machine projection rejects non-eight-byte
  copies. [CFG tests](../tests/test_jit_cfg_materializer.cpp) verify stack
  aliases, IDs, overlays, duplicate arguments and selective helper routing.
  All 55 focused tests and `ninja -C build-debug all check` passed.
- [x] **5.5a Version 2 runners and shared fixtures.** The C++ fixture
  schedule uses the mixed core. Validation checks reads before writes
  at each complete position. The runners and Python harness matched all
  12 shared fixtures, including exact copy order and alias indices.
  All 61 focused C++ tests, the CLI check, 26 Python tests and
  `ninja -C build-debug all check` passed.
- [x] **5.5b Generation and coverage.** The [generator](../tests/materializer_differential/strategies.py)
  tracks types by offset and applies writes after all phase reads. All 32
  Python tests passed, including independent generation checks and mutations
  of slot metadata, copy order and cycle save type. All 100 comparisons
  matched at seed 4200 with default bounds (Python 3.15.2, Hypothesis 6.170.15).
  Input coverage counted 44 fixtures with slot type changes, 22 with mixed
  cycles, 23 with opposing dependencies and 16 with aliases. In 22 outputs
  a temporary was used while a different class's save was live. Counts overlap.
- [x] **5.5c Differential contract and verification.** The [version 2 contract](../proofs/jit/materializer-differential-format.md)
  documents the shared subset and Lean-only widths. At `fcc1d95a` the Lean
  build, audit and three runner suites passed, as did the C++ CLI check,
  12 focused C++ tests and 32 Python tests. All 12 directed comparisons
  matched. Both runners reproduced the embedded example exactly.
- [x] **5.6a Forward summaries and helper prediction.** In test-only
  [verification.cpp](../tests/materializer_differential/verification.cpp),
  infer incoming type requirements and sparse origins once per complete
  position. Reject inconsistent reads and predict helpers from changed
  origins independently of production composition and observed targets.
  All 65 focused C++ tests, the CLI check, 32 Python tests and
  `ninja -C build-debug all check` passed.
- [x] **5.6b Joint verification.** The streaming `JointVerifier` checks each
  read against the minimum incoming typing, compares final program origins
  and counts program writes. Direct tests cover alternative valid copies,
  mixed cycles and failures of each check. All 72 focused C++ tests, the
  CLI check, 32 Python tests and `ninja -C build-debug all check` passed.
- [x] **5.6c Projection integration.** Verify each position in the
  [projection](../tests/materializer_differential/projection.cpp), resetting
  execution state between positions. Test corrupt copies and routing separately
  from [comparator mutations](jit-register-allocation-materialization.md#negative-tests-for-the-differential-comparator).
  All 74 focused C++ tests, the CLI check, 32 Python tests and
  `ninja -C build-debug all check` passed. Both runners reproduced the
  documented example exactly.
- [x] **5.7 Campaign.** At `6bbc7159` all 32 Python tests passed, including
  the 12 directed comparisons. The [seeded campaign](../proofs/jit/materializer-differential-format.md#recorded-campaign-results)
  matched all 1,100 generated graphs across seeds 4200–4204. The C++ joint
  verifier accepted every output. All ten coverage counters were positive
  for every seed. No failures needed replay or new fixtures.

## Review gate before Stage 6

Four reviews of `0f8e3b9f` compared the C++ path with the
[design](jit-register-allocation-materialization.md) and
[Lean implementation](../proofs/jit/CloverJIT/). No lowering discrepancy
was found under the stated assumptions. The shared format exercises
eight-byte accesses and cannot observe unrelated live-through values.

- [x] **Storage and composition.** Trace register identity, stack extents,
  access metadata and scratch separation through the C++ target. Check
  first-destination order, last-writer access and typed backwards lookup
  against [Composition](../proofs/jit/CloverJIT/Composition.lean).
- [x] **Resolution.** Compare readiness updates, stable tie breaking,
  substitutions, cycle saves and scratch lifetimes with
  [ResolverStep](../proofs/jit/CloverJIT/ResolverStep.lean) and the
  [resolver invariants](../proofs/jit/CloverJIT/ResolverInvariants.lean).
- [x] **Assembly.** Check position boundaries, helper prediction and
  routing against [Block](../proofs/jit/CloverJIT/Block.lean) and
  [Assembly](../proofs/jit/CloverJIT/Assembly.lean). Review concrete
  bindings, original IDs and overlays at the Machine projection boundary.
- [x] **Verification.** Compare input summaries and streamed checks with
  [SparseOrigins](../proofs/jit/CloverJIT/SparseOrigins.lean) and
  [JointVerification](../proofs/jit/CloverJIT/JointVerification.lean).
  Identify shared assumptions or coverage gaps the campaign cannot detect,
  including widths outside the shared format and live-through values.

- [x] **5.8 Review cleanup.** Pin [acyclic opposing dependencies](../tests/materializer_differential/fixtures/opposing_dependencies.json)
  with an exact graph and coverage assertions. Document [canonical integer
  spelling](../proofs/jit/materializer-differential-format.md#integer-spelling)
  and refresh the design's mixed implementation references and campaign record.
  All 13 directed comparisons, 32 Python tests, 74 focused C++ tests,
  the CLI check and `ninja -C build-debug all check` passed.

## Stage 6 — Production integration and retirement

- [x] **6.1a Shared transfer representation.** Use one typed transfer,
  phase, sequence and schedule concept. Map the current bundle classes to
  GPR64 and SIMD64 when constructing transfers. Select the resolver
  explicitly, keeping production on the per-class algorithm and the
  differential runner on the mixed algorithm. A shared CFG test checks
  their distinct copy orders on the same schedule. All 121 focused C++
  tests, 32 Python tests, the CLI check and `ninja -C build-debug all check`
  passed. All 100 comparisons at seed 4200 matched with unchanged coverage.
- [x] **6.1b Publication validation.** Verify typed regular and fixed
  transfers and resolved stack extents. Preserve occurrence assignments
  and distinct exit and arm sequences. Check fixed copies and termination
  positions. Reject unsupported widths before composition, including a
  narrow or wide transfer that would disappear through cancellation.
  Both resolvers rejected cancelling swaps within one point and across
  entry/before and exit/edge. All 130 focused C++ tests, 32 Python tests,
  the CLI check and `ninja -C build-debug all check` passed. All 100
  comparisons at seed 4200 matched with unchanged coverage.
- [x] **6.2a Transfer sequence validity.** Track the current allocation
  type at each storage identity over a complete position. Check all reads
  before applying phase writes. Require unique destinations per phase and
  reject distinct interfering extents across all accesses, including
  discarded ones. Test mixed sequences independently and retain the legacy
  slot-class restriction in production until the 6.3 switch.
  All 135 focused C++ tests, 32 Python tests, the CLI check and
  `ninja -C build-debug all check` passed.
- **6.2b Live-through interference — deferred to the register allocator proof.**
  Establish that the chosen schedule preserves unrelated live values,
  including those absent from the transfers. Check split positions against
  fragment boundaries, edge arguments against successor parameters and
  fixed operand writes against liveness. Include scratch exclusion for
  all program assignments. Keep existing bundle interference and scratch
  checks in place. The materializer proof assumes a valid input schedule.
- [x] **6.3 Switch production.** The [backend](../src/jit/aarch64_backend.cpp)
  selects the mixed resolver. Publication accepts same-phase slot retyping
  and rejects inconsistent later reads. Allocation policy and Machine widths
  are unchanged. All 211 focused C++ tests (including 76 AArch64 execution
  tests), 32 Python tests, the CLI check and `ninja -C build-debug all check`
  passed. All 100 comparisons at seed 4200 matched with unchanged coverage.
- [x] **6.4 Integration regressions.** The [production adapter cases](jit-register-allocation-materialization.md#integration-tests-for-production-adapters)
  passed, including branch fusion, side-exit recovery, spills, fallthrough
  and unencodable stack accesses. Explicit schedules cover mixed-slot
  reuse that the current allocator avoids.
  [`RoutesEqualTargetsAndBackedgeInSourceArmOrder`](../tests/test_jit_cfg_materializer.cpp)
  now uses the mixed resolver for helper routing, backedge cancellation
  and cancellation on one arm. It preserves distinct argument order on
  the two arms. All 271 focused C++ tests, the CLI check and
  `ninja -C build-debug all check` passed.
- [x] **6.5a Retire the old C++ path.** Removed per-class composition,
  resolution and the lowering template argument. Kept the schedule
  interface and shared copy types. Migrated distinct schedule, composition,
  resolver and projection tests. All 257 focused C++ tests, the CLI check
  and `ninja -C build-debug all check` passed.
- [x] **6.5b Final verification and documentation.** At `e6bd52e3` the
  Lean build, 82 axiom guards, three Lean runner suites, C++ CLI check,
  55 focused C++ tests, 32 Python tests and `ninja -C build-debug all check`
  passed. Both runners matched all 13 directed fixtures and agreed on all
  1,100 generated graphs. All ten [coverage counters](../proofs/jit/materializer-differential-format.md#recorded-campaign-results)
  matched the previous run for every seed. The [verification record](jit-register-allocation-materialization.md#verification-record)
  and [README](../proofs/jit/README.md#checking-the-c-implementation)
  describe the eight-byte comparison boundary.
- [ ] **6.6 JIT Lean CI.** Add a standalone job to the
  [workflow](../.github/workflows/cmake-multi-platform.yml) using the
  pinned JIT toolchain. Build the Lean project, check the axiom audit
  and run the format, runner and CLI suites independently of the VM build.

**Done** — Production uses one resolver for the supported allocation types.
The proof audit, exact differential results and integration tests refer to
the same implementation. Future allocator policy and wider machine
accesses remain independent work.
