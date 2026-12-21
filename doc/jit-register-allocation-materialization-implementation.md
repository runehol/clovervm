# JIT Register Allocation Materialization Implementation Plan

| Field | Value |
|---|---|
| Document type | Implementation plan |
| Status | Complete |
| Implementation | All six stages complete. The AArch64 backend uses the rebuilt Machine CFG. |
| Scope | Prove the executable Lean algorithm, reproduce it in C++, then switch the VM to the new materializer |
| Owning layers | Lean owns the model and proofs. The JIT owns allocation, materialization, projection and emission. The differential harness checks correspondence. |
| Validated against | [Integration tests](#53e-verify-the-final-implementation) and [post-integration checks](#stage-6-c-simplification) |
| Supersedes | N/A |

The [design](jit-register-allocation-materialization.md) defines the contract.
Work in order. Each numbered slice is a reviewable change. Check a box
only after the work is complete and its verification passes. Leave partial work
open and record what remains beside it.

| Stage | Finish line |
|---|---|
| [1. Executable Lean algorithm](#stage-1-executable-lean-algorithm) | Run composition and resolution on one register class |
| [2. Lean proofs](#stage-2-lean-proofs) | Prove transfer correctness, then lift it through scheduling and CFG assembly |
| [3. C++ materializer](#stage-3-c-materializer) | Build a verified emission CFG from supplied schedules without switching the backend |
| [4. Differential testing](#stage-4-differential-testing) | Compare complete C++ and Lean results, including helper routing |
| [5. VM integration](#stage-5-vm-integration) | Publish real allocations, emit and execute the rebuilt CFG, then retire the old path |
| [6. C++ simplification](#stage-6-c-simplification) | Remove redundant adapters and interfaces from the integrated path |

The proof starts at the **published schedule**. Preserve its effects for
arbitrary incoming contents, even if the allocation is wrong. Proving SSA
dataflow, constraint satisfaction and recovery belongs to separate allocator
work. Differential tests check the C++ implementation against the Lean model.

## Stage 1. Executable Lean algorithm

Start with a single uninterrupted transfer sequence. No CFG, instruction
semantics or C++ adapter is needed yet. Follow the [GC project](../proofs/gc/README.md)
with a standalone Lake project under `proofs/jit/`. Include examples in
the default `lake build` from the first slice.

### 1.1 Locations, phases and copies

- [x] Pin the toolchain and define the [typed locations and transfers](jit-register-allocation-materialization.md#transfer-model).
  Require unique destinations per phase. Permit fan-out and self-copies.
- [x] Exercise both classes, empty phases and repeated destinations across
  phases. Check that duplicate destinations within a phase, scratch
  endpoints in a scheduled transfer and cross-class moves are rejected.

Verified with a clean `lake build` in [the JIT Lean project](../proofs/jit/README.md)
using Lean 4.35.0, including the guarded type errors.

### 1.2 Independent effect specification

- [x] Implement [lookup and origin](jit-register-allocation-materialization.md#transfer-semantics)
  with one backward fold. Interpret each inserted copy as a singleton
  phase. Compare program destinations while retaining scratch origins.
- [x] Trace a swap on both sides. Delete the save and show the resulting
  scratch origin. Also show that an overwritten read with no surviving
  effect is harmless.

Verified with a clean `lake build` on Lean 4.35.0. The
[effect examples](../proofs/jit/CloverJIT/TransferEffectExamples.lean)
cover phase order, scratch dependence and stack copies.

### 1.3 Compose parallel phases

- [x] Implement [composition](jit-register-allocation-materialization.md#composition)
  in first-destination order. Package uniqueness and absence of identities
  in `NormalizedTransfer`.
- [x] Check cancelling swaps, cancellation followed by reinsertion, fan-out
  after a swap and a regular spill followed by a fixed operand copy.
  Compare the exact ordered assignments as well as their effects.

Verified with a clean `lake build` on Lean 4.35.0. The
[composition examples](../proofs/jit/CloverJIT/CompositionExamples.lean)
check exact assignment order and effects at every fixture location.
The normalization proofs depend only on `propext` and `Quot.sound`.

### 1.4 Resolve a normalized transfer

- [x] Implement [one resolver step](jit-register-allocation-materialization.md#resolution).
  Keep `AnyLocation` sources, cached readiness and stable priority order.
  Use at most one substitution, `save` or `reuseLoad`.
- [x] Implement total recursion by pending length. Keep `temporary` local
  to a stack-to-stack copy. Check the readiness flags against a full
  rescan after each step in the directed examples.
- [x] Pin exact output for multiple readers, a store that releases a load,
  register and stack fan-out, disjoint cycles and a stack swap using both
  scratch roles. Check effects against slice 1.2.

Verified with a clean `lake build` on Lean 4.35.0. All 13
[resolver examples](../proofs/jit/CloverJIT/ResolverExamples.lean)
check exact output, effects at input endpoints and cached readiness
against a full rescan. The length and termination proofs use only `propext`.

## Stage 2. Lean proofs

Keep each theorem in the default build. Follow the [GC axiom audit](../proofs/gc/CloverGC/Audit.lean)
for public claims. Reject proof holes and new assumed correctness axioms.
Finish the sequence proof before adding block machinery.

### 2.1 Composition correctness

- [x] Prove that destination collection covers exactly the written
  locations, once each. Prove [lookup after composition](jit-register-allocation-materialization.md#composition-correctness)
  equals the scheduled origin for retained, cancelled and absent destinations.
- [x] Prove every retained endpoint occurs in the input. Build and audit
  the composition claims.

Verified with a clean `lake build` on Lean 4.35.0. The
[default audit](../proofs/jit/CloverJIT/Audit.lean) checks destination
coverage, uniqueness, `compose_correct` and `compose_locations`.
All four depend only on `propext` and `Quot.sound`.

### 2.2 Resolver step

- [x] Establish the initial invariants and prove their preservation.
  Include accurate readiness, unique destinations, no identities and no
  pending read of `temporary`. Prove why only the writer of the consumed
  source can become newly ready.
- [x] Prove that a stuck list consists of cycles and leaves `saved` free.
  Prove the [one-step equality](jit-register-allocation-materialization.md#one-resolver-step)
  for no substitution, load reuse and cycle saving. Include a swap whose
  residual phase still reads `saved`.

Verified with a clean `lake build` on Lean 4.35.0, including the
intermediate swap in [ResolverExamples.lean](../proofs/jit/CloverJIT/ResolverExamples.lean).
The seven audited claims for selection, initialization, cycles, readiness,
[invariants](../proofs/jit/CloverJIT/ResolverInvariants.lean) and
[step correctness](../proofs/jit/CloverJIT/ResolverProofs.lean) depend
only on `propext` and `Quot.sound`.

### 2.3 Whole sequence

- [x] Split the backward fold over concatenation and induct on pending
  length. Combine resolution with composition to prove
  `scheduledEffect phases = copyEffect (lowerSequence phases)`.
- [x] Prove [no new program locations](jit-register-allocation-materialization.md#no-new-program-locations)
  separately. Show why a dead load from an unrelated slot passes effect
  equality but violates this property. Audit both theorems.

Verified with a clean `lake build` on Lean 4.35.0, including the
[dead-load counterexample](../proofs/jit/CloverJIT/SequenceExamples.lean).
The [whole-sequence theorems](../proofs/jit/CloverJIT/SequenceProofs.lean)
`lowerSequence_correct` and `lowerSequence_locations` both passed the
default audit with only `propext` and `Quot.sound`.

### 2.4 Scheduling and block lowering

- [x] Implement the [block types](jit-register-allocation-materialization.md#block-interface),
  `schedule` and `Block.map`. Prove ordered phase coverage independently
  of effect equality. Include entry before a lone terminator and the
  full exit sequence on both arms before arm-specific transfers.
- [x] Prove the map composition law, [block theorem](jit-register-allocation-materialization.md#block-theorem)
  and instruction preservation. Check original copies remain opaque,
  equal targets retain distinct arms and locations stay local to each position.

Verified with a clean `lake build` on Lean 4.35.0, including 18
[block examples](../proofs/jit/CloverJIT/BlockExamples.lean) and seven
audited [block claims](../proofs/jit/CloverJIT/BlockProofs.lean).
The audit found only `propext` and `Quot.sound`.

### 2.5 Assembly and CFG lookup

- [x] Build `Block Copies LoweredArm`. Derive targets and helper lookup
  from each arm. Prove [routing](jit-register-allocation-materialization.md#arm-routing-theorem)
  and lift it through `transformCFG`. Prove target resolution assuming
  all original targets exist.
- [x] Exercise absent sources, terminals, self-edges, equal targets,
  unconditional helpers and cancellation on just one arm. Run the full
  Lake build with examples and audits before starting C++.

Verified with a clean `lake build` on Lean 4.35.0, including 19
[assembly examples](../proofs/jit/CloverJIT/AssemblyExamples.lean).
The [CFG proofs](../proofs/jit/CloverJIT/AssemblyProofs.lean) add nine
claims to the default audit. All 29 claims passed with only `propext`
and `Quot.sound` across the project.

## Stage 3. C++ materializer

Use supplied schedules and real graph construction. Keep the existing
backend path active until the new one has passed differential testing.
For C++ changes, run focused tests while iterating and
`ninja -C build-debug all check` before completing each slice.

### 3.1 Transfer representation and composition

- [x] Define the [schedule views](jit-register-allocation-materialization.md#allocator-output)
  using `PhysicalLocation` endpoints and explicit register classes. Supply
  fixture schedules at all four transfer points without running allocation.
- [x] Implement the same ordered composition as Lean. Reuse the directed
  cases from 1.3 and check exact order, normalization and class separation.

Verified with all six [composition tests](../tests/test_jit_transfer_composition.cpp)
and `ninja -C build-debug all check`.

### 3.2 Sequential copies

- [x] Port the resolver step and loop with linear searches and stable
  removal. Preserve the three priorities, single substitution and
  readiness update. Keep scratch roles abstract.
- [x] Run the 1.4 cases against exact copy lists. Check that a remaining
  reader blocks a write and a load redirect can release it immediately.

All 12 [resolver tests](../tests/test_jit_transfer_resolver.cpp) passed,
including exact copy order and independent execution of both forms.
Debug checks recompute readiness after each step. The full
`ninja -C build-debug all check` passed.

### 3.3a Machine IR level and CFG rules

- [x] Add [`IRLevel::Machine`](jit-register-allocation-materialization.md#machine-instructions-and-verification)
  and its generated instruction kinds. Check that every MachineSSA instruction
  remains legal and that existing levels keep their instruction sets.
- [x] Extend [CFG verification](../src/jit/cfg_verifier.cpp). Initially require
  empty Machine edge arguments. Step 5.2e.2 revises this rule.
  Test parameterless helpers, unavailable definitions and incompatible
  operands. Keep existing SSA edge checks at other levels.
- [x] Verify reused side-exit regions against MachineSSA legality. Exercise a
  valid region containing `BoxF64` in a Machine graph.

All 37 focused CFG and instruction schema tests passed, along with
`ninja -C build-debug all check`.

### 3.3b Location attributes

- [x] Add typed [instruction attributes](../src/jit/instruction.h) for
  `PhysicalRegister` and `StackLocation`. Test one-word register and
  two-word stack encodings in [storage tests](../tests/test_jit_storage.cpp).
  Round-trip both register classes, all stack kinds and signed offsets.

All 22 focused tests and `ninja -C build-debug all check` passed.
The attribute tests check exact word contents and round trips for all
128 register combinations and both extremes of the signed offset range.

### 3.3c Copy instructions and verification

- [x] Declare `RegisterMove`, `RegisterLoadStack` and `RegisterStoreStack`
  in the [instruction schema](../src/jit/instruction.def) for Machine
  only. Check generated accessors, stack-first alignment and inline storage.
- [x] Reject malformed copy attributes and cross-class moves. Verify the
  three kinds are legal in Machine block bodies and rejected in
  side-exit regions and at other IR levels.

All 97 focused tests and `ninja -C build-debug all check` passed.
The tests cover identity moves, printed locations and rejection of
Machine copies in MachineSSA blocks and side-exit regions.

### 3.3d Transfer sequence ownership

- [x] Return [transfer sequences](jit-register-allocation-materialization.md#allocator-output)
  by value with two inline phase descriptors. Keep the transfers borrowed
  and pass sequences to composition and resolution by const reference.
- [x] Test that locally assembled descriptors survive a schedule query
  and that concatenating sequences preserves transfer storage and order.

All 19 focused transfer tests and `ninja -C build-debug all check` passed.

### 3.4a Block-local lowering

- [x] Implement the templated block algorithm. Apply the placement
  table once per block and lower each class independently. Check
  instruction and arm order with a recording output adapter.

All 24 focused tests and `ninja -C build-debug all check` passed.
The original block tests checked query
counts, copy placement and independent helper decisions for each arm.

### 3.4b CFG projection

- [x] Adapt the final instruction as the terminator. Emit GPR copies
  before SIMD copies at each position.
- [x] Implement [fresh CFG projection](jit-register-allocation-materialization.md#assembling-the-emission-cfg)
  with the production builder. Reuse originals and side exits, rebuild
  branches with the ID overlay and append helpers in deterministic order.
  Resolve scratch roles at projection. Fixtures supply resolved stack cells.
- [x] Check publication, normal and exception entries, parameter IDs,
  `bytecode_state_order`, loop depths and overlay lookup. Empty and fully
  cancelled schedules must still yield a fresh CFG.

All 27 focused tests and `ninja -C build-debug all check` passed.
The [projection tests](../tests/test_jit_cfg_materializer.cpp) exercise
the [CFG materializer](../src/jit/cfg_materializer.h) with published
graphs, including equal-target arms and a cancelled backedge.

## Stage 4. Differential testing

### 4.1a Shared format and Lean runner

- [x] Define the [allocated CFG input and shared symbolic output](../proofs/jit/materializer-differential-format.md)
  with a matched example, following the [GC precedent](../proofs/gc/differential-format.md).
- [x] Decode and validate fixtures in Lean. Run `transformCFG`, enumerate
  originals and helpers, and test exact output and malformed inputs.

The [Lean runner and tests](../proofs/jit/README.md#materializer-differential-runner)
passed the Lake build, axiom audit, format, exact-output and CLI checks.
The [shared example](../tests/materializer_differential/fixtures/example.json)
matches the documented input and output pair.

### 4.1b.1 C++ fixture decoder

- [x] Decode the [shared input](../proofs/jit/materializer-differential-format.md#input)
  into owning fixture types. Resolve locations into production transfers
  and preserve phase, assignment and arm order.
- [x] Test the shared example and malformed inputs, including scratch
  reservations, duplicate destinations and stack class conflicts within
  uninterrupted sequences.

The [decoder tests](../tests/materializer_differential/test_format.cpp)
passed alongside the existing materializer tests (32 focused tests total).
`ninja -C build-debug all check` passed.

### 4.1b.2 C++ input graph and schedule adapter

- [x] Build real `MachineSSA` graphs with the production builder. Record
  fixture identities for original blocks and instructions.
- [x] Adapt fixture-owned transfers to `TransferSchedule` and invoke
  `materialize_cfg`. Test original edge lookups and published graphs.

The [runner tests](../tests/materializer_differential/test_runner.cpp) check
borrowed phase storage, equal-target arms, sparse IDs and a cancelled
self-edge. All 34 focused tests and `ninja -C build-debug all check` passed.

### 4.1b.3 C++ symbolic projection and CLI

- [x] Serialize the published `Machine` CFG in the shared output format.
  Derive helper identities independently of observed targets.
- [x] Add the standalone `materializer_cpp` runner. Check the shared example
  against its expected result and exercise CLI failures.
- [x] Test [projection checks](../proofs/jit/materializer-differential-format.md#producing-comparable-results)
  before serialization, including branch identity, conditions, parameters,
  edge arguments, scratch bindings and concrete stack attributes.

The [projection tests](../tests/materializer_differential/test_runner.cpp)
and [CLI checks](../tests/materializer_differential/check_cli.cmake) passed,
along with all 37 focused tests and `ninja -C build-debug all check`.
At this stage the CFG verifier rejected nonempty Machine edge arguments.
A direct comparison of both executables matched on the shared example
and six temporary variants covering cancellation, helper routing and cycles.

### 4.1c Comparator and directed fixtures

- [x] Run identical directed fixtures through both runners. Validate and
  compare [complete symbolic graphs](jit-register-allocation-materialization.md#differential-tests-for-the-materializer)
  before layout and check hand-written expectations.

The [host Python suite](../proofs/jit/materializer-differential-format.md#comparing-both-runners)
passed all eight tests. Both executables matched each other and the
hand-written results for all ten [directed fixtures](../tests/materializer_differential/fixtures).
Failure tests covered malformed output, subprocess failures, replay and
agreement on an incorrect result. `ninja -C build-debug all check` passed.

### 4.2a Validate the comparator with single-output mutations

- [x] Require rejection of every [single-output mutation](jit-register-allocation-materialization.md#negative-tests-for-the-differential-comparator).
  First compare successful results from both runners. Change only the C++
  output and require a graph mismatch with both runner statuses successful.

All ten [mutations](../tests/materializer_differential/test_mutations.py)
produced `GraphMismatch` after passing output validation.
`python3 -m unittest discover -s tests/materializer_differential` passed
all 18 tests. `ninja -C build-debug all check` passed.

### 4.2b Bounded Hypothesis campaigns

- [x] Generate valid fixtures with independently varied phase counts,
  shared slot classes within each uninterrupted sequence, and targeted
  cycles, fan-out and cancellation. Include loops and equal targets.
- [x] Run the [directed cases](jit-register-allocation-materialization.md#differential-cases)
  and bounded Hypothesis campaigns. Record commands, seeds and case counts.
  Retain failing inputs and both outputs for replay. Resolve discrepancies
  before connecting the production allocator.

The [recorded campaigns](../proofs/jit/materializer-differential-format.md#recorded-campaign-results)
matched on all 100 smoke comparisons and 1,000 main comparisons across
four seeds. All 24 host Python tests and `ninja -C build-debug all check`
passed. These comparisons exercise fixture schedules before VM integration.

## Stage 5. VM integration

### 5.1a Target scratch configuration

- [x] Require both GPR and SIMD definitions in `AllocationConstraints`.
  Allow an empty allocation order for an unused class. Require a named
  [scratch pair](jit-register-allocation-materialization.md#target-configuration)
  per class and validate it before allocation.
- [x] Migrate AArch64, synthetic configurations and the legacy materializer.
  Replace the insufficient-scratch regression with configuration checks
  and retain the successful all-stack cycle.

The [configuration tests](../tests/test_jit_allocation_constraints.cpp)
cover incomplete and reversed definitions and invalid scratch pairs.
All 91 focused tests and `ninja -C build-debug all check` passed.

### 5.1b Publish resolved transfer schedules

- [x] Publish [resolved transfers](jit-register-allocation-materialization.md#publishing-transfers-after-assignment)
  after final assignment and edge reconciliation. Resolve spill slots in
  the input adapter using the shared frame layout. Expose fixed operand
  copies after regular transfers.

The [publication tests](../tests/test_jit_register_allocator.cpp) exercise
the standalone adapter after assignment, including a spill followed by a
fixed copy. Production compilation still uses the legacy materializer.
All 93 focused tests and `ninja -C build-debug all check` passed.

### 5.1c Publish occurrence assignments

- [x] Provide occurrence lookup for inputs, results and temporaries,
  including effective fixed operands. Exercise the default assignment
  and sparse input overrides across split ranges.

[`publish_allocation`](../src/jit/allocation_publication.cpp) builds both
views from one occurrence index and frame layout. The
[tests](../tests/test_jit_register_allocator.cpp) cover repeated operands,
spilled carriers, temporaries, stack fallback and lookup after allocator
intermediates are destroyed. All 94 focused tests and
`ninja -C build-debug all check` passed.

### 5.1d.1 Verify publication independently

- [x] Extend the [allocator verifier](jit-register-allocation-materialization.md#allocator-verification).
  Derive expected locations from final fragments and frame metadata independently
  of publication. Check every occurrence lookup and all regular and fixed
  transfers at their owning CFG points. Reject missing and orphaned transfers.

The [publication tests](../tests/test_jit_register_allocator.cpp) caught
a missing override when a guard forwarded a value between two splits.
Publication now compares against the operand's named definition. All 96
focused tests and `ninja -C build-debug all check` passed.

### 5.1d.2 Verify materializer preconditions

- [x] Check destination uniqueness after alias resolution, register classes
  and scratch exclusion. Check slot classes across uninterrupted sequences,
  including exit combined with each arm separately.

The [verifier tests](../tests/test_jit_register_allocator.cpp) cover
aliased destinations, identity copies, register classes, scratch operands
and slot reuse across instructions and mutually exclusive arms. All 98
focused tests and `ninja -C build-debug all check` passed.

### 5.1d.3 Exercise the new builder with real allocations

- [x] Feed verified publications to the new CFG builder. Inspect spills at
  calls, duplicate edge arguments, conditional helpers and empty schedules.
  Keep normal compilation on the legacy path.

The [integration tests](../tests/test_jit_register_allocator.cpp) verify
that duplicate arguments require just one `x13 ← x6` move and leave `x6`
available. They also cover a shared branch target, an empty schedule,
a forwarding guard between splits and a spill across a call. All 101
focused tests and `ninja -C build-debug all check` passed.

### 5.1e.1 Prevent spill-slot collisions at transfer boundaries

- [x] In [spill-slot assignment](../src/jit/register_assigner.cpp), free a
  slot only when `previous.end < next.start`. Keep liveness half-open.
  The old reload and new store share a transfer point when the endpoints
  coincide. Apply the rule uniformly, including to same-class spills.
- [x] Reproduce the collision under AArch64 constraints with two boxing
  calls and eight live tagged values. Check that the SIMD reload and GPR
  store use different offsets and pass publication verification. Cover
  touching same-class spills and retain reuse after a gap.

Both [touching-interval regressions](../tests/test_jit_register_allocator.cpp)
failed with the previous rule. With strict separation both pass publication
verification, and the existing gap case still reuses one slot. All 103
focused tests and `ninja -C build-debug all check` passed.

### 5.1e.2 Preserve exact stack locations in sparse assignments

- [x] Omit an input override only when the effective location matches
  the fallback exactly, including stack kind. Preserve offset-only alias
  equality for transfers and keep the verifier independent. Test a split
  from an incoming parameter through a register to an outgoing argument
  at the same offset.

The [stack-kind regression](../tests/test_jit_register_allocator.cpp)
failed before the fix. Both override decisions now use
[`PhysicalLocation::exactly_matches`](../src/jit/physical_location.h).
All 104 focused tests and `ninja -C build-debug all check` passed.

### 5.1e.3 Check fixed-copy request coverage

- [x] Cross-check fixed-copy requests against the original constraints
  by instruction, operand index and destination register. Reject missing
  or duplicate requests even when the carrier already holds the value
  in the required register. Composition may still eliminate identities.

The [identity-copy regression](../tests/test_jit_register_allocator.cpp)
reproduced the missing request before the fix. The verifier now rejects
missing, duplicate, unexpected and misdirected requests. Publication
retains the valid identity until composition. All 105 focused tests and
`ninja -C build-debug all check` passed.

### 5.1e.4 Align differential fixture ID bounds

- [x] Specify unsigned 64-bit block and instruction IDs in the
  [materializer differential format](../proofs/jit/materializer-differential-format.md).
  Exercise both runners at `2^64 - 1` and `2^64` for block IDs, targets
  and instruction IDs. Require agreement on acceptance and rejection.

The [boundary tests](../tests/materializer_differential/test_compare.py)
confirm both runners preserve `0` and `2^64 - 1` and reject `-1` and
`2^64` at decoding. The Lean build and format, runner and CLI tests,
all 26 differential tests and `ninja -C build-debug all check` passed.

### 5.2 Migrate one AArch64 emitter

Keep normal compilation on the legacy path through 5.2. Migrate the
[emitter](../src/jit/aarch64_cfg_emitter.cpp) one instruction family at
a time, running the existing emission tests throughout. Template the
internal implementation over the assignment lookup during migration.
After 5.2e.2 each path passes only its emission CFG.

```cpp
template <typename Assignments>
void generate_aarch64_assembly(const ControlFlowGraph &graph,
                               const Assignments &assignments,
                               const SideExitBindings &bindings,
                               AArch64MacroAssembler &assembler,
                               MachineAddress side_exit_thunk);
```

| Path | Emission CFG | Assignment lookup |
|---|---|---|
| Legacy | Allocator-rewritten MachineSSA | Adapter over `LocationAssignments` |
| New | Rebuilt Machine | `OccurrenceAssignments` with `InstructionIdOverlay` |

### 5.2a Own the allocation through emission

- [x] Promote [`allocate_and_materialize`](../src/jit/aarch64_backend.cpp)
  into production code. Return `PublishedAllocation` and `MaterializedCFG`
  together in `AllocationAndCFG`. The compilation session owns graph storage.
- [x] Share one frame layout between schedule publication, occurrence
  lookup and spill extent. Run the 5.1d.3 fixtures through the production
  entry point and check that allocation errors propagate.

The [allocator overload](../src/jit/register_allocator.cpp) verifies the
publication before returning it. The [integration fixtures](../tests/test_jit_register_allocator.cpp)
check one spill slot at offset `-5` and propagation of
`RequiresSplittingOrSpilling` and `MissingBytecodeStateOrder`. All 73
focused tests and `ninja -C build-debug all check` passed.

### 5.2b Share the assignment lookup interface

- [x] Give both adapters `input(instruction, operand_index)`, `result(id)`
  and `temporary(id, index)`. Borrow the backing assignments. Use the
  [overlay](jit-register-allocation-materialization.md#instruction-id-overlay)
  to translate rebuilt branch IDs before looking up overrides.
- [x] Check a rebuilt branch with a sparse override, a fallback to the
  named definition, two uses of one value in different locations, results
  and temporaries. Check legacy lookups against `LocationAssignments`.

For input lookup, [`EffectiveAssignments`](../src/jit/emission_assignments.h)
consults the overlay only for conditional branches. The
[rebuilt branch test](../tests/test_jit_register_allocator.cpp) distinguishes
the definition in `x0`, condition in `x1` and temporary in `x2`. All 75
focused tests and `ninja -C build-debug all check` passed.

### 5.2c Emit explicit copies

- [x] Add `RegisterMove`, `RegisterLoadStack` and `RegisterStoreStack` to
  shared dispatch. Read location attributes directly. Retain the nine
  SSA copy cases and enforce the input IR level at each entry point.
- [x] Check both register classes, scratch registers and stack offsets.
  Exercise copies without consulting occurrence assignments.

The [emitter](../src/jit/aarch64_cfg_emitter.cpp) uses Machine dispatch
and retains the MachineSSA assertion at the legacy CFG entry point.
The [encoding test](../tests/test_aarch64_execution.cpp) calls the typed
copy helpers directly, including identity moves and frame slot `-32`.
All 64 AArch64 execution tests and `ninja -C build-debug all check` passed.

**Follow-up for large frames.** The [AArch64 address encoder](../src/jit/aarch64_assembler.cpp)
aborts outside the directly encodable range of `-32` through `4095`
eight-byte frame slots. Slot `-33` already needs a different addressing
sequence. A copy can be part of a cycle where one scratch register holds
a saved value and the other carries a stack-to-stack transfer. Address
generation must preserve both live values. Cover that case and both
offset boundaries when adding large-frame support.

### 5.2d.1 Migrate ordinary lookups on the legacy path

- [x] Use [`LegacyAssignments`](../src/jit/emission_assignments.h) in the
  [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp) and its helpers.
  Resolve inputs by operand index, results by definition and temporaries
  by index. Keep fixed clobbers explicit. Convert resolved locations to
  registers or stack slots independently of lookup.
- [x] Run existing emission and execution tests with the legacy entry point.
  Keep the legacy CFG caller on the existing lookup until 5.2d.2c.

All 72 focused AArch64 execution, transition and allocation integration
tests and `ninja -C build-debug all check` passed.

### 5.2d.2a Build the side-exit binding table

- [x] Add [resolved bindings and dense IDs](jit-register-allocation-materialization.md#prepare-side-exit-bindings-before-emission).
  Template construction over the assignment adapter. Walk the emission CFG
  once, resolving recovery operands at each owner into ordered
  `TransitionLocation` values. Intern by region and locations in first-use
  order. Retain the owner lookup and unique bindings only.
- [x] Test both adapters, empty tables, all owner kinds, zero arguments,
  repeated and reordered locations, and different regions. Check that
  identical SSA arguments can have different IDs across occurrences and
  distinct SSA arguments with equal locations share an ID in one region.

The [table tests](../tests/test_aarch64_transition.cpp) cover all eight
owner kinds. The [allocation fixture](../tests/test_jit_register_allocator.cpp)
distinguishes the same argument in `x0` at a guard and `x1` at a terminal.
All 82 focused tests and `ninja -C build-debug all check` passed.

### 5.2d.2b Generate transitions from resolved bindings

- [x] Make the [transition program emitter](../src/jit/transition_program_emitter.cpp)
  consume a resolved binding directly. Check region arity and preserve
  parameter order. Remove the separate argument-location span and keep
  assignment lookup outside transition generation.
- [x] Migrate transition fixtures and verify execution, repeated arguments
  and rejection of mismatched arity. Keep the legacy CFG caller working
  until 5.2d.2c.

The [transition tests](../tests/test_transition_program_emitter.cpp) execute
recovery from repeated register locations in parameter order and reject
both missing and extra arguments. All 83 focused tests and
`ninja -C build-debug all check` passed.

### 5.2d.2c Use binding IDs throughout emission

- [x] Prepare the table once before [AArch64 emission](../src/jit/aarch64_cfg_emitter.cpp).
  Reuse it for a far-pool retry with fresh labels per attempt. Replace
  pending exits and the deduplication map with label lookup by binding ID.
  Emit transitions in binding order. Remove the old SSA binding and
  [late assignment lookup](../src/jit/aarch64_transition.cpp).
- [x] Use binding ID equality for exit sharing and adjacent inline tag
  guard fusion. Check compatible guards with different checked registers.
  Changing the region or one recovery location must prevent both fusion
  and sharing. Test deterministic ordering and the pool retry path.

The [emission test](../tests/test_aarch64_transition.cpp) checks the
conditional branch targets and transition bytes for fused guards, separate
guards sharing an exit and distinct exits, including a far-pool retry.
All 82 focused tests and `ninja -C build-debug all check` passed.

### 5.2d.3 Instantiate the shared emitter

- [x] Template the internal emitter and its lookup helpers over the
  [assignment interface](jit-register-allocation-materialization.md#emitter-responsibilities).
  Pass the original and emission CFGs. Keep the MachineSSA entry point
  and add a Machine entry point with `EffectiveAssignments`. Enforce the
  expected IR level at each entry point.
- [x] Exercise both adapters, including side exits. Dispatch explicit copies
  through the rebuilt CFG. Check an input whose register differs from its
  definition and a temporary whose register differs from the result.
  Keep comparison/branch fusion on the legacy path until 5.2e.1.

The [execution tests](../tests/test_aarch64_execution.cpp) overwrite the
original input register before comparison and spill an F64 across a native
call. The [recovery test](../tests/test_aarch64_transition.cpp) executes
the emitted transition with different values in the definition and exit
registers. All 85 focused tests and `ninja -C build-debug all check` passed.

### 5.2e.1 Fuse comparisons with rebuilt conditional branches

- [x] Resolve rebuilt branch conditions through the overlay. For comparison
  fusion, check the original SSA condition and both original edge argument
  lists. Use the emission graph for adjacency and targets. Check that a
  branch-only comparison skips boolean materialization and that a helper
  on either arm receives the boolean when needed.
- [x] Check that an intervening copy prevents fusion and the rebuilt branch
  tests the condition in its assigned register.

The [execution test](../tests/test_aarch64_execution.cpp) covers both
outcomes for a branch-only comparison, a helper on either arm and a
moved condition. It checks the register encoded in the truthiness test
because the old register can still hold the same boolean. All 86 focused
tests and `ninja -C build-debug all check` passed.

### 5.2e.2 Preserve outgoing edge arguments

- [x] In the [CFG verifier](../src/jit/cfg_verifier.cpp), check that Machine
  arguments refer to available source definitions. Skip target parameter
  count and representation matching only at Machine. Keep SSA checks intact.
- [x] In the [projection adapter](../src/jit/cfg_materializer.cpp), copy each
  original arm's arguments onto the edge leaving the rebuilt source, in
  order with duplicates. Keep helper parameters and outgoing arguments
  empty. Test direct and routed arms, including two arms to one target.
- [x] In the [differential projection](../tests/materializer_differential/projection.cpp),
  compare each argument vector with the corresponding original arm before
  serialization. Reject missing, changed or extra arguments and arguments
  on helper exits. Run the differential suite with unchanged Lean and JSON.
- [x] Use the rebuilt branch alone for [fusion](jit-register-allocation-materialization.md#comparison-and-branch-fusion).
  Remove the original CFG from emission and retry calls. Keep ID translation
  internal to occurrence lookup. Update both paths and their callers.
- [x] Add a coalesced edge test where the successor consumes the boolean
  without a copy. Retain both helper arms, the branch-only case and the
  moved condition. Run focused tests and `ninja -C build-debug all check`.

The [projection tests](../tests/test_jit_cfg_materializer.cpp) exercise
opposite argument orders on two arms to one target. The [execution
test](../tests/test_aarch64_execution.cpp) returns the coalesced boolean
directly in `x0`. All 129 focused tests, 26 differential tests and
`ninja -C build-debug all check` passed. The seed 4200 campaign matched
all 100 cases, including 53 with helpers.

### 5.2e.3 Emit both CFGs in reverse postorder

- [x] Compute [reverse postorder](../src/jit/block_order.cpp) inside shared
  assembly generation for both MachineSSA and Machine on each attempt.
  Compute fallthrough from the next emitted block. Preserve block IDs,
  CFG storage order and side-exit binding order.
- [x] Exercise true, false and neither successor falling through using
  CFG topology. Check that a straight-line source → helper → target
  emits the copies without either jump. Cover conditional arms, loops
  and exception entries.

The [execution tests](../tests/test_aarch64_execution.cpp) check that the
straight-line helper emits only a move and return, exercise all three
conditional fallthrough cases and verify the loop and exception entry
jump targets. All 132 focused tests and `ninja -C build-debug all check`
passed.

### 5.2f Execute spilled F64 recovery

- [x] Exercise [side-exit transition emission](../src/jit/aarch64_transition.cpp)
  with an F64 defined in a register and spilled at the exit. Resolve the
  source through occurrence lookup, check that `BoxF64` reads the spill
  offset, then execute the transition and verify the boxed value reaches
  the intended interpreter slot. Give the old register a different value.

The [recovery test](../tests/test_aarch64_transition.cpp) fixes the exit
use to a spill slot because the call-clobber fixture reloaded the value
before the exit. It checks the materialized store and executes the emitted
transition with `3.25` at frame offset `-7` and `99.0` in the saved SIMD
register. The interpreter accumulator receives a boxed `3.25`. All 24
focused tests and `ninja -C build-debug all check` passed.

### 5.2g.1 Print assigned Machine operands

- [x] Add an [IR printer](../src/jit/ir_print.cpp) overload taking
  `EffectiveAssignments`. Annotate parameters and results by definition,
  and each input by instruction and operand index. Leave edge arguments
  symbolic. Keep the ordinary formatter available without annotations.
- [x] Print explicit Machine copies as `x2 = mov x0`,
  `v3 = load spill_slot(-7)` and `spill_slot(-7) = store v3` in both
  modes. Check repeated variadic arguments, split locations, a rebuilt
  conditional branch and explicit copies.

The [printer tests](../tests/test_jit_ir_print.cpp) show one value in
two call argument registers and trace a saved value through a spill at
a guard and a reload before return. Both IR and allocation dumps use
`x0` and `v0` for registers and `gpr` and `simd` for classes. All 64 focused
tests and `ninja -C build-debug all check` passed.

### 5.2g.2 Observe both graphs

- [x] Wire [both observer callbacks](jit-register-allocation-materialization.md#compilation-observer)
  and the [dump tool](../src/cli/jit_dump.cpp). Observe MachineSSA before
  allocation and verified Machine before emission. Pass the emitter's
  effective lookup to `on_machine_ir`.
- [x] Orchestrate the new backend path through emission, retaining
  `AllocationAndCFG` while both consumers borrow the publication and overlay.
  Check callback order and both dumps through a real compilation.
  Use the temporary `JitCompilerOptions::materializer` selector to opt the
  dump tool and integration tests into `Materializer::Rebuilt`. Keep
  `Materializer::Legacy` as the default until 5.3.

The [execution tests](../tests/test_aarch64_execution.cpp) check the
legacy default with an observer and execute rebuilt guarded addition and
both arms of an identity comparison. CLI checks for both functions showed
MachineSSA followed by annotated Machine IR and disassembly. All 92 focused
tests and `ninja -C build-debug all check` passed.

### 5.2h Exercise the complete backend

- [x] Run focused compilation and execution tests through the new backend
  path from lowering through code publication. Cover real allocation,
  helper routing, spills, recovery and observation together. Check the
  published spill extent and run the legacy backend tests before switching
  normal compilation in 5.3.

The [execution tests](../tests/test_aarch64_execution.cpp) use two entry
paths because interpreter tail entry requires zero spill slots. One test
observes a SIMD spill before boxing and a reload in the false-arm helper,
then runs the published code through standalone native entry and checks
both the result and the single spill slot. The zero-spill test traces an
interpreted caller to confirm native execution for floats and recovery at
`Sub` for integers. All 122 focused tests, including legacy coverage, and
`ninja -C build-debug all check` passed.

### 5.3 Switch compilation and retire the old path

#### 5.3a Switch normal compilation

- [x] Remove the temporary selector and use the rebuilt CFG for every
  backend compilation. Require the Machine observer callback. Remove the
  two materializer skips from the Python source tests.
- [x] Compile and publish the reduced [duplicate-edge regression](jit-allocation-materialization-script.md#required-duplicate-edge-alias-regressions)
  directly and check its result. Confirm the focused fixture emits only
  `x13 ← x6` and preserves `x6`.

The [execution test](../tests/test_aarch64_execution.cpp) checks publication
and results for the original input and a second input that takes the
`hi = mid` edge. The JIT dump produced both IR stages and disassembly.
All 125 focused tests and `ninja -C build-debug all check` passed.

[Automatic tiering](callee-owned-frame-convention.md#compiled-entry-and-recovery)
remains separate work. Repeat the tiered regression when it returns.
A temporary 100-call trigger reproduced the legacy abort in both
`bisect._right` and `textwrap._long_word_end`. Both source tests passed
with the rebuilt backend. The latter function entered native code 118
times. The former published with nine spill slots and stayed interpreted.
The ordinary source tests alone cannot establish compilation.

#### 5.3b.1 Migrate tests that allocate registers

- [x] Move the eight direct callers of the legacy allocating overload to
  `allocate_and_materialize`. Check copies in the rebuilt graph, preserve
  original side-exit references and use occurrence assignments for recovery.

All 129 focused tests and `ninja -C build-debug all check` passed.

#### 5.3b.2 Migrate hand-assigned fixtures

- [x] Move the remaining emitter and transition tests with explicit locations
  to effective assignments. Preserve control over register and stack locations
  without running allocation. Retire tests specific to the legacy adapter.

The [test helper](../tests/jit_assignment_test_support.h) owns the default
locations and an empty instruction ID overlay for hand-built Machine graphs.
The former adapter test now checks input, result and temporary lookups through
this helper. All 129 focused tests and `ninja -C build-debug all check` passed.

#### 5.3c.1 Remove the legacy materializer

- [x] Delete the legacy adapter, obsolete materializer rewrites, fixups
  and location remapping. Keep the emitter templates for the next slice.
  Preserve the [transition emitter's](../src/jit/transition_program_emitter.cpp)
  use of the shared parallel assignment resolver.

The [allocator integration tests](../tests/test_jit_register_allocator.cpp)
now check both pointer loads on return. All 179 focused C++ tests, 26
differential harness tests and `ninja -C build-debug all check` passed.
The 100-example campaign with seed 4200 matched Lean exactly.

#### 5.3c.2 Simplify emitter signatures

- [x] Replace the migration-only assignment templates in the AArch64 emitter
  and side-exit binding construction with `EffectiveAssignments`. Fold the
  pool retry into `emit_aarch64_from_cfg` and reuse the side-exit bindings
  across both emission attempts.

All 130 focused tests and `ninja -C build-debug all check` passed.

#### 5.3d Retire SSA stack accesses

- [x] Retire `LoadStack` and `StoreStack` and their F64 and Pointer variants.
  Use `RegisterLoadStack` and `RegisterStoreStack` for explicit Machine
  transfers. Preserve the frame-relative encoding tests.
- [x] Keep `Mov`, `MovF64` and `MovPointer` as ordinary SSA instructions
  through allocation and AArch64 emission. The materializer treats them
  as opaque original instructions.

The [AArch64 tests](../tests/test_aarch64_execution.cpp) check that all three
move IDs survive materialization, emission succeeds and explicit stack
transfers retain their encodings. All 173 focused tests and
`ninja -C build-debug all check` passed.

#### 5.3e Verify the final implementation

- [x] Repeat the Lake build and axiom audits, differential campaigns,
  [production integration cases](jit-register-allocation-materialization.md#integration-tests-for-production-adapters)
  and full Debug checks on the final tree. Record results and update
  implementation status only after verification succeeds.

The clean Lean 4.35.0 build passed all 29 [guarded axiom checks](../proofs/jit/CloverJIT/Audit.lean).
The audited claims depend only on `propext` and, for 25 claims, `Quot.sound`.
The format, runner and CLI executables, 26 Python harness tests and the
directed expected-output comparison passed. All 1,100 comparisons across
[seeds 4200–4204](../proofs/jit/materializer-differential-format.md#recorded-campaign-results)
matched exactly, reproducing the recorded coverage counts including the smoke run.

The final integration pass added checks at three boundaries.

- [Real allocation](../tests/test_jit_register_allocator.cpp) routes a swap
  on a loop backedge through a helper to the rebuilt loop. A
  [supplied schedule](../tests/test_jit_cfg_materializer.cpp) forces an
  exit swap to cancel on just one of two arms sharing a target.
- [Native execution](../tests/test_aarch64_execution.cpp) returns the
  correct duplicated value on both arms. Two disjoint F64 spills use one
  published slot and reload from the expected offset across native calls.
- The backend observer receives both IR levels with an empty schedule and
  resolves two occurrences of the same call argument to `x1` and `x2`.

All 472 focused tests and `ninja -C build-debug all check` passed. The Lean
proof starts at the published schedule. Allocator correctness, automatic
tiering and large-frame addressing remain separate work.

## Stage 6. C++ simplification

Keep the Lean algorithm, proof boundary and differential format unchanged.
Update the corresponding C++ design sections with each slice. Run focused
tests and `ninja -C build-debug all check` before checking off each slice.

### 6.1 Materialize real CFG blocks directly

- [x] Keep the `TransferSchedule` template for production and differential
  fixtures. Pass the original `Block` and concrete builder directly through
  [CFG materialization](../src/jit/cfg_materializer.h). Remove the generic
  input and output protocol, `AllocatedBlockView` and both C++ edge wrappers.
  Use each original edge for its transfers, target and arguments.
- [x] Migrate distinct mock block tests
  to [real CFG tests](../tests/test_jit_cfg_materializer.cpp) before removing
  the mocks. Check query counts, terminal-only entry composition, equal targets,
  cancellation on one arm and SIMD-only helpers. Repeat the exact Lean/C++
  comparisons from 5.3e, including helper order and the branch ID overlay.

All 35 focused tests, the directed C++ CLI check, 26 Python harness tests
and `ninja -C build-debug all check` passed. All 1,100 comparisons across
seeds 4200–4204 matched exactly and reproduced the recorded coverage counts.

### 6.2 Keep transfer phases at publication

- [x] Key native bundle transfers solely by `TransferPoint`. Remove
  `TransferPhase` from the allocator and keep fixed operand fixups separate.
  Give [publication](../src/jit/allocation_publication.cpp) named regular and
  fixed-copy groups and return nonempty groups in that order.
- [x] Preserve independent verification of the published sequence. Check
  regular-only, fixed-only and spill-then-fixed-copy schedules.

All 87 focused tests and `ninja -C build-debug all check` passed.
The trusted-call spill test checks both the ordered phases and the
composed source of the fixed copy.

### 6.3 Consolidate occurrence assignment storage

- [x] Move result and temporary maps into `OccurrenceAssignments` alongside
  sparse input overrides. Replace `LocationAssignments` and its builder with
  direct assignment methods shared by publication and hand-built fixtures.
  Keep `EffectiveAssignments` as the borrowing view over assignments and the
  rebuilt branch ID overlay.
- [x] Check named-definition fallback, split inputs, exact stack kinds,
  rebuilt branch inputs and temporaries, IR printing and native emission.

All 180 focused tests and `ninja -C build-debug all check` passed.
The hand-assigned integration test also checks that a fixed register
matching the named definition supersedes a prior spill override.

### 6.4 Inline AArch64 moves, loads and stores

- [x] Inline the three encodings in the instruction switch and remove the
  helper functions. Exercise `generate_aarch64_assembly` with a
  Machine block and empty assignments in the [encoding test](../tests/test_aarch64_execution.cpp).
- [x] Retain exact GPR and SIMD instruction checks for loads, moves, identity
  moves and stores at the existing frame offsets.

All 101 focused AArch64 tests and `ninja -C build-debug all check` passed.
The encoding test emitted all eight expected words through the CFG emitter
with empty occurrence assignments.
