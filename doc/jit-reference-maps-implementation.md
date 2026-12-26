# Implementing JIT reference maps through Machine IR

Use this checklist with the [reference map design](jit-reference-maps.md).
The deliverable is a verified Machine graph built from optimized Core IR.
Its dump shows the transfers, map ID and writable roots at every poll and
collecting call. Existing executable JIT paths must keep working throughout.

Each numbered step is an independently buildable change. Check off work as
it lands. Record the implementing commit or commit range in the table once
the code and focused tests are in place. The numbers give a suggested
landing order. The prerequisites show which changes actually need one another.

| Step | Prerequisites | Commit |
|---|---|---|
| [1. Separate lowering from emission](#1-separate-lowering-from-emission) | None | — |
| [2. Give stack areas distinct identities](#2-give-stack-areas-distinct-identities) | None | — |
| [3. Support fixed stack clobbers](#3-support-fixed-stack-clobbers) | 2 | — |
| [4. Compute reference maps during publication](#4-compute-reference-maps-during-publication) | 2 | — |
| [5. Carry maps between graphs](#5-carry-maps-between-graphs) | 4 | — |
| [6. Support polls in MachineSSA and Machine](#6-support-polls-in-machinessa-and-machine) | 5 | — |
| [7. Lower Core polls](#7-lower-core-polls) | 1, 6 | — |
| [8. Lower native calls](#8-lower-native-calls) | 7 | — |
| [9. Lower managed calls with register arguments](#9-lower-managed-calls-with-register-arguments) | 8 | — |
| [10. Support stack-passed managed arguments](#10-support-stack-passed-managed-arguments) | 3, 9 | — |

Steps 4–7 build the map machinery from the consumer back to the producer.
Step 8 introduces shared call constraints, error propagation and stack-only
map checks. Step 9 reuses those facilities without depending on the native
ABI. Step 3 can land any time after step 2 and before step 10.

## 1. Separate lowering from emission

- [ ] Generalize [side-exit lowering](../src/jit/side_exit_lowering.cpp)
  into `lower_to_machine_ssa(session, graph)`. Select sunk instructions
  and plan exits against the original Core graph inside the pass. Commit
  one rewrite and update existing callers.
- [ ] Extract [`lower_to_aarch64_machine_ir`](jit-reference-maps.md#shared-aarch64-lowering-entry-point)
  in the [AArch64 backend](../src/jit/aarch64_backend.cpp). Return the
  session-backed Machine graph, effective assignments and spill extent.
  Keep link-register preservation, constraints and allocation in this path.
- [ ] Make `compile_to_aarch64` call the shared path and then emit. Preserve
  error propagation and call each IR observer exactly once.
- [ ] Lower an existing Core graph with a side exit without a code cache
  or thunk. Check the sunk `BoxF64`, recovery operands and observer order.
  Run the same supported graph through the existing execution path.

## 2. Give stack areas distinct identities

- [ ] Rename `LocalOrTemporary` to `FrameHeader` in [physical locations](../src/jit/physical_location.h),
  entry constraints, instruction encoding, printing and all fixtures.
  Keep incoming parameters, spills and header fields FP-relative. Only
  outgoing arguments use the managed call-time SP.
- [ ] Include area in equality, hashing, [transfer storage](../src/jit/transfer_storage.h),
  occupancy, fixed-cell validation, overlap checks and feasibility. Sort
  extents by area before offset. Preserve same-area aliasing and the
  existing negative spill offsets.
- [ ] In [`emit_copies`](../src/jit/cfg_materializer.cpp), call `fatal` on a
  resolved store into the header in Debug and Release. Allow header loads,
  eliminated identity copies and explicit backend link-register saves.
- [ ] Extend [Lean storage equality](../proofs/jit/CloverJIT/Allocation/Feasibility.lean)
  and [frame layout](../proofs/jit/CloverJIT/Allocation/FrameLayout.lean)
  to preserve the area across typed accesses to the same cell. Update
  concrete targets, examples and proofs.
- [ ] Carry area through the C++ and Lean encoders, decoders and storage
  projections in both differential suites. Update the [Python comparator](../tests/allocation_differential/compare.py)
  and [fixture generator](../tests/materializer_differential/strategies.py).
- [ ] Use synthetic transfers to check that incoming and outgoing cells
  at offset 32 require a copy, while a same-cell move disappears. Keep
  a spill at −8 live. Force a mixed join and a split that would write a
  header field. Verify both fault and a field-preserving join succeeds.

## 3. Support fixed stack clobbers

- [ ] Extend [allocation constraints](../src/jit/allocation_constraints.h)
  to express fixed stack clobbers alongside register clobbers.
  Give each reservation a unique occurrence anchor.
- [ ] In the [live-range scanner](../src/jit/regalloc/live_range_scanner.cpp),
  create a Late definition with no uses for each clobbered cell. Handle
  an empty register mask with nonempty stack clobbers.
- [ ] Generalize the [C++ validator](../src/jit/regalloc/problem.cpp) and
  [Lean occurrence rules](../proofs/jit/CloverJIT/Allocation/Problem.lean)
  together. Preserve fixed-location validity and temporary constraints.
- [ ] With synthetic constraints, accept an Early use followed by a Late
  clobber of that cell. Reject a conflicting Late use, an Early clobber
  and any use supplied by the clobber. Check independent areas at the
  same offset in both models.

## 4. Compute reference maps during publication

- [ ] Define the IR-owned `ReferenceMap` as a vector of `PhysicalLocation`
  and `ReferenceMapId` as its dense index. Keep `ReferenceMapSite` in
  the allocator with an Early position and ID.
- [ ] Extend [`publish`](../src/jit/regalloc/publication.cpp) to take a
  position-ordered span of sites and the map count. Add the map array
  to `RegisterAllocationPlan`. Update all callers and structured bindings.
  Graphs without stops pass an empty span and zero count at this step.
- [ ] Fill maps in the existing final-slice loop. Apply the
  [single-interval rule](jit-reference-maps.md#one-rule-for-both-kinds-of-stop)
  before visiting occurrences. Skip structural header cells, preserve
  other live copies and leave unused indices empty.
- [ ] In [publication tests](../tests/test_jit_allocation_publication.cpp),
  supply synthetic sites directly. Compare against an independent
  site-first calculation for reordered IDs, holes, touching intervals,
  transfer-only spills, reused storage and live tagged copies.
  Use no CFG or poll opcode in these tests.

## 5. Carry maps between graphs

- [ ] Add CFG ownership and read-only access to the [map array](jit-reference-maps.md#representation-and-ownership).
  Core has no entries. Direct MachineSSA construction appends empty maps.
- [ ] Stage new IDs in [`RewriteContext`](../src/jit/graph_rewriter.h).
  Check index capacity, append on commit and preserve existing indices
  across rewrites. Never recycle holes.
- [ ] Pass the source map count to publication. Move the completed array
  through [`RegisterAllocation`](../src/jit/regalloc/allocator.h) into the
  Machine graph before `GraphBuilder::finalize()`. Keep MachineSSA unchanged.
- [ ] Test builder and rewrite allocation, unused entries and independent
  graph lifetimes within the session. Exercise transport with unused
  indices and empty maps. Step 6 supplies the first real owners.

## 6. Support polls in MachineSSA and Machine

- [ ] Add `EffectProfile::MayEnterSafepoint`, the map ID attribute and
  `PollWithRefMap` at both machine levels in [instruction definitions](../src/jit/instruction.def).
  Cover attribute storage, decoding, reconstruction and IR printing.
- [ ] Record one site per instruction carrying the effect during scanning,
  even for operand-free polls. Check IDs before indexing in Release and
  Debug. Move sites through `ScanResult` and `AssignedProblem` to publication.
- [ ] Preserve allocatable registers at polls. Account for the slow path
  in [link-register preservation](../src/jit/aarch64_link_register_preservation.cpp).
  Reject executable emission of unsupported mapped instructions in both builds.
- [ ] Extend the [CFG verifier](../src/jit/cfg_verifier.cpp) to check effect
  and ID agreement, unique in-range owners, empty MachineSSA maps and
  legal, distinct Machine locations. Print each owner's ID and Machine roots.
- [ ] Build MachineSSA directly. Clone, remove and reorder polls. Check a
  surviving empty map, an invalid ID with zero roots and a graph with all
  polls removed. Simulate relocation through a register swap, a join,
  a loop backedge and a reload under pressure. Leave stale copies untouched.

## 7. Lower Core polls

- [ ] Add the standalone Core `Poll` carrying the effect and no ID.
  Preserve reachable polls during optimization. Keep scheduling within
  the block and respect effect ordering and pointer lifetimes.
- [ ] Lower each poll to `PollWithRefMap` with a fresh ID in the rewrite
  from step 1. Preserve the effect and commit the empty entry with its owner.
- [ ] Run optimized Core graphs through the shared AArch64 entry point.
  Check instruction order, ID ownership, inserted copies and printed
  maps. Verify no-stop graphs retain existing behavior.

## 8. Lower native calls

- [ ] Introduce `NativeCall`, `NativeCallWithRefMap` and `NoSafepointCall`.
  Keep target, explicit tagged arguments and tagged result. Preserve
  `MachineState` for both families. Only the collecting family gets a map.
- [ ] Migrate existing trusted calls to `NoSafepointCall` across translation,
  verification, constraints, link-register handling and supported emission.
  Retain target and arity checks. Keep rejection of raising helpers
  independent of safepoint eligibility. Leave `BoxF64` specialized.
- [ ] Apply the [native ABI](jit-reference-maps.md#native-calls).
  Use Early `x1`–`x7`, implicit thread state from `x25` into `x0` and
  a Late result in `x0`. Propagate unsupported arity as a compilation
  error through the backend and diagnostic paths.
- [ ] Implement the common mapped-call rule. Reserve all allocatable
  registers Late, omitting the fixed result from explicit clobbers.
  Require stack-only call maps.
  Preserve platform clobbers for non-collecting calls.
- [ ] Test zero, seven and eight arguments, unused results, a raise-only
  helper, repeated inputs and a tagged value surviving a collecting call.
  Verify existing trusted calls still execute and mapped calls cannot emit.

## 9. Lower managed calls with register arguments

- [ ] Replace Core `PythonCall` and its in-repo users with the separate
  [managed call families](jit-reference-maps.md#call-instructions-and-lowering).
  Store the resolved compiled target and interpreter return offset.
  Keep the closure operand separate from the adapted argument range.
- [ ] Lower both families to their `WithRefMap` variants. Preserve result
  uses, allocate distinct IDs and apply the same mapped-call reservation
  and stack-only verification rules to each.
- [ ] Use Early `x0`–`x7` for ordinary arguments, Early `x20` only for the
  closure and Late `x0` for the result. Clobber `x20` and `x24` Late.
  Reject managed overflow recoverably until step 10.
- [ ] Test zero and eight arguments, two closures sharing code, argument
  and result reuse of `x0`, recovery-only liveness and a surviving value
  reloaded after return. Reject executable managed calls.

## 10. Support stack-passed managed arguments

- [ ] Compute the maximum managed overflow count before assigning any
  stop's constraints. Return the outgoing reservation separately from
  the spill extent in the allocated CFG.
- [ ] For zero-based `i >= 8`, use Early `OutgoingCallArgument(8 * (i - 8))`
  in the caller and fixed `IncomingParameter(32 + 8 * (i - 8))` in the
  callee. Keep the production interpreter entry limit until adapters exist.
- [ ] Reserve every outgoing argument cell with a Late clobber at each poll
  and mapped call, including native calls and managed calls with no
  overflow. Exclude alignment padding.
- [ ] Test a poll before the largest call, odd overflow counts, reuse
  across arities and staging on an incoming edge. Check that live incoming
  parameters and spills survive a nested call and no outgoing root survives.
- [ ] Inspect a final Machine dump for both managed families, both native
  families and polls. Verify a staged argument can supply a side-exit
  operand while retaining its outgoing area identity through Machine IR.

## Verification and stopping point

- [ ] For each code change, run its focused checks and
  `ninja -C build-debug all check`. Exercise the specified fatal and
  recoverable failures in Release too.
- [ ] For changes to the Lean model or fixture formats, run
  `lake build` and `lake build CloverJIT.Audit` in `proofs/jit`, then the
  affected [differential suites](../proofs/jit/README.md#build).
- [ ] Confirm existing executable paths still pass and no new poll or
  collecting call produces executable code.

Stop at Machine IR. [Executable integration](jit-reference-maps.md#executable-integration)
covers bytecode call specialization, fused entry, adapters, frame
capacity, outgoing offset resolution, PC binding, scanning and resumption.
Exception unwinding and frame elision remain separate work.
