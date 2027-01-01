# Generational Copying GC Implementation

## Collection modes

Nursery pressure triggers a minor collection until eight minors have
completed since the last full collection. The next nursery crossing
triggers a full collection. Stable pressure and explicit full requests
always take precedence.

Python `gc.collect(0)` requests a minor. An explicit minor alone always runs
a minor. Both `gc.collect()` and positive generations request a full
collection. The VM records [statistics](#pressure-accounting-and-collection-statistics)
for each collection.

| Runtime behavior | Evidence |
|---|---|
| Full moving GC evacuates all young heaps and replaces the old heap. It sweeps stable storage. | [VM orchestration](../src/runtime/virtual_machine.cpp), [full collection tests](../tests/test_gc_mark_phase.cpp) |
| 50 of 54 layouts start movable. `CodeObject`, `JitCodeObject`, `Shape` and `HandleChunk` stay stable. Immortal allocation is separate. | [Layout registry](../src/memory/native_layout_registry.h), [placement contract](generational-copying-gc.md#heap-spaces-and-movement-policy) |
| Construction and pre-store barriers record owners. VM-owned sets survive thread exit. Full collection and teardown retire records before invalidating headers. | [PR #287](https://github.com/runehol/clovervm/pull/287), [barriers](../src/gc/write_barrier.h), [VM lifetime tests](../tests/test_thread_state.cpp) |
| Inverse shape transitions are strong. Callback-free Python weak references use weak repair. | [Shape ownership](generational-copying-gc.md#shape-transition-ownership), [WeakReference](../src/builtin_types/weak_reference.h), [Python lifetime tests](../tests/python/test_weakref.py) |
| Young and stable heaps have separate 4 MiB budgets. Both post `AllocationPressure`. Forced reclamation posts `ExplicitFullCollection`. | [Allocation pressure](../src/memory/allocation_pressure.h), [gc module](../src/runtime/gc_module.cpp), [request tests](../tests/test_thread_state.cpp) |

[Interpreter loop safepoints](#interpreter-loop-safepoints) now service pressure
inside call-free loops.

## Collection scheduling

### From allocation to a pending request

Bind each heap to its counter at construction. The allocator reports capacity
acquired. Only the policy decides whether a pressure event warrants a full
collection. Use the existing [safepoint action flags](../src/memory/safepoint_requests.h)
for reasons and a separate enum for the selected operation.

Keep a single `AllocationPressure` action alongside the two explicit
requests. The inline threshold check in [AllocationPressure](../src/memory/allocation_pressure.h)
posts that action once per crossing. The hot poll needs no heap information.
`CollectionPolicy::select_for_pressure()` reads
`stable_.over_budget()` with a relaxed load. Stable pressure always requires
a full collection, including simultaneous crossings. Otherwise the pressure
is from the nursery. A disabled budget never reports over budget.

Charge mutator slab acquisitions once, including cached and oversized mappings.
Keep expansion charges in [BumpSpace](../src/memory/bump_heap.cpp),
[StableSizeClass](../src/memory/stable_size_class.cpp) and
[StableHeap](../src/memory/stable_heap.cpp). An allocation within an existing
slab adds no pressure. Old and immortal heaps have no pressure counter. A zero
budget disables requests. Only the crossing charge posts an action.

The VM constructs `SafepointRequests` before `gc::CollectionPolicy` and
the policy before the heaps that borrow its counters. The [policy](../src/gc/collection_policy.h)
owns the counters, selection logic and always-on collection statistics.

All threads share two counters. Young heaps charge `nursery_` and
stable heaps charge `stable_`. The bindings survive cursor resets.
Budget changes and counter resets require quiescent mutators.

### Explicit requests and safepoints

`VirtualMachine::request_collection(CollectionKind)` posts the corresponding
explicit action. It never runs the collector inline. The
[gc module](../src/runtime/gc_module.cpp) owns argument validation and the
translation from Python generations. Keep forced reclamation and existing
full-collection fixtures explicitly full.

Preserve the [interpreter poll](../src/runtime/interpreter.cpp) and frame
publication protocol. The hot poll reads one relaxed pending flag. Requests
accumulate independently, including repeated requests and bare test polls.
The pending flag alone does not synchronize mutators. Inspect and clear the
flags only after synchronizing with all requesters and keeping them quiescent
through clear. The VM currently services requests on its single mutator.

At a committed poll, [ThreadState](../src/runtime/thread_state.cpp) publishes
the frame before entering `complete_safepoint()` under `NoActiveThreadScope`.
The VM runs at most one collection. In
[`complete_safepoint()`](../src/runtime/virtual_machine.cpp) the policy
selects work first. If enabled, the verifier checks the original graph before
either collector runs. The VM consumes served actions before tracing and
calls `completed(sample)` once per collection.

A bare poll leaves budgets and heaps intact. The VM clears served actions
before rearming forced collection. Execution resumes from the repaired
accumulator and frame cells. An explicit Python request is serviced on
intrinsic return before Python resumes.

### Selection and completion

An explicit minor alone always runs a minor. The
[policy](../src/gc/collection_policy.cpp) applies the first matching rule.

| Pending work | Selected operation |
|---|---|
| Explicit full or stable pressure | Full |
| Nursery pressure after eight completed minors | Full |
| Nursery pressure below the limit or explicit minor | Minor |
| No collection reason | None |

Each completed minor resets nursery pressure and increments the count up
to eight, including explicit minors. Stable charges survive minors. A full
collection resets both counters and the count. The [request tests](../tests/test_thread_state.cpp)
cover coalescing, selection and rearming.

## Remembered-set verification

With `CLOVERVM_VERIFY_REMEMBERED_SETS` enabled, the
[VM](../src/runtime/virtual_machine.cpp) indexes the immortal and thread
sets, including retired threads, before each minor and full collection.
The [verifier](../src/gc/remembered_set_verifier.h) walks strong and weak
edges from ordinary roots with its own visited set. Remembered records
never seed traversal. The walk leaves weak targets and collector marks
unchanged.

A reachable `OldRemembered` owner must have a record. An `Old` owner
with any young edge fails the [check](../src/gc/remembered_set_verifier.cpp).
Extra records are legal. The walk shares the VM's root enumeration and
layout scanners. It cannot detect an omitted root or scanner slot, an
edge overwritten before the walk, or a missed store masked by another
record for the same owner. A bare poll does not run the verifier.

| Area | What existing tests establish |
|---|---|
| Recording and reset | [Set tests](../tests/test_gc_remembered_set.cpp) and [barrier tests](../tests/test_gc_write_barrier.cpp) cover filtering, deduplication across threads, repeated stores, embedded owners, block reuse and handoff. [Verifier tests](../tests/test_gc_remembered_set_verifier.cpp) include an overwritten edge and conservative records. |
| Publication and retirement | [Thread tests](../tests/test_thread_state.cpp) cover constructor recording, immortal exemptions, dead and forwarded owners, stable slot reuse and teardown. The forwarding fixture explicitly seeds the promoted owner's record. [VM minors](../tests/test_gc_minor_collection.cpp) exercise a real departing thread's store and nursery, and distinguish minor retention from full sweep. |
| Recording after collection | [VM minors](../tests/test_gc_minor_collection.cpp) exercise aliases, cycles, promotion and recording again after reset. [Dictionary overwrites](../tests/test_dict.cpp) exercise both dictionary representations over two generation-zero requests. |
| Storage growth | [VM minors](../tests/test_gc_minor_collection.cpp) distinguish list, dictionary and overflow backing growth from overwrites and check bulk fill and swap. |
| Classes and modules | [VM minors](../tests/test_gc_minor_collection.cpp) follow transition names on stable shapes and repair dependency cells across slot reuse and array growth. |
| Field stores and cached targets | [VM minors](../tests/test_gc_minor_collection.cpp) replay cache-only call targets and check cached attribute and global writes, closure cells and exception payloads. |
| Published constants | [Bytecode](../tests/test_gc_minor_collection.cpp) and [JIT](../tests/test_jit_code_object.cpp) tests keep stable owners and check repaired young constants after a minor. |
| Handles and weak edges | [Overflow handle tests](../tests/test_native_layout_descriptor.cpp) check deduplication. [VM minors](../tests/test_gc_minor_collection.cpp) repair an existing stable chunk, immortal owners, weak-only and strongly aliased targets and a young child behind a weakly reachable old instance. [Isolated tests](../tests/test_gc_real_layout_evacuation.cpp) also exercise remembered weak slots. |
| Strong caches | [Cache fills](../tests/test_gc_write_barrier.cpp) check caller membership separately for attribute, global, call and operator sites. [Expanded calls](../tests/test_expanded_call.cpp) cover plan replacement. [SafepointAfterLargeAllocation](../tests/test_gc_mark_phase.cpp) checks a cache-only target under nursery pressure with a manually supplied barrier. |

## Minor and full collections

The [VM](../src/runtime/virtual_machine.cpp) shares `visit_collection_roots`
and `reset_young_spaces` across both paths. The [tracing collector](../src/gc/tracing_collector.h)
is independent of scheduling. The [adapter](../src/gc/clover_heap_adapter.h)
defines which targets participate.

| Phase | `run_minor_collection()` | `run_full_collection()` |
|---|---|---|
| Freeze sources | All young heaps, including retired threads' heaps | All young heaps and current old heap |
| Select destinations | Append to current old heap, no stable selection | Fresh old heap, select all stable heaps for sweep |
| Before first root | Keep all remembered sets intact | Reset every set while recorded headers are still valid and unforwarded |
| Seed traversal | Add roots and call `add_remembered_owner` for each recorded owner | Add roots only |
| Finish | Promote all young survivors immediately, drain strong work and finish weak repair, then reset sets | Evacuate movable survivors, trace reachable stable and immortal owners and finish weak repair |
| Before storage reuse | Notify the trace observer, skip stable sweep | Notify the trace observer, destroy dead stable objects and publish free slots |
| Retire | Clear source flags and drop borrows, keep the old heap | Clear source flags and drop borrows, replace old heap |

Enumerate the published accumulator and code, managed frames, native roots,
thread and VM persistent cells and canonical builtin classes. A root pointing
at an unselected stable object does not scan its fields in a minor. Its
young edges require remembered coverage, including handles stored in stable
overflow chunks. Include the immortal set and sets retained after thread exit.

Both paths keep source mappings valid through weak repair. After dropping
all borrows, [reset live heaps](../src/memory/bump_heap.cpp) in place.
Retain each ordinary cursor slab and release the rest. Retired nurseries
release every slab. The [slab pool](../src/memory/slab_pool.h) keeps a cache limit
of four default allocation budgets or the most recent full collection's
ordinary destination slab count, whichever is larger. Collector allocation failure
after forwarding starts is fatal. Never resume a partially rewritten heap.

An unswept old owner can retain a young target longer than a full trace
would. A subsequent full collection distinguishes conservative retention
from a leak.

## Pressure accounting and collection statistics

The [accounting contract](generational-copying-gc.md#stage-10b1-accounting-contract)
covers live and retired heaps. The VM snapshots both at collection entry and records [samples](generational-copying-gc.md#collection-samples)
by collection kind and overall. Collector timing excludes the verifier and
test observers. A bare poll produces no sample.

## Python generation selection

`gc.collect(0)` requests a minor.
`gc.collect()` defaults to generation 2 and every positive generation requests
a full collection. Negative generations post no request. The [Python tests](../tests/python/test_gc.py) cover
integer subclasses, live aliases and young cycles. The
[VM tests](../tests/test_thread_state.cpp) disable pressure, promote a
cycle and drop its strong roots by returning from a helper frame. An
explicit minor leaves the old cycle intact until a subsequent full
collection clears the weak reference.

## Initial scheduling measurements

The initial policy uses 4 MiB per budget and a limit of eight minors. In a local Release experiment with verification off, a temporary
driver allocated about 144 MiB of floats per run. Each round cleared an old,
preallocated list, retained a fraction of the new floats in it and polled
on nursery pressure. It also allocated 32 KiB of dead stable handle slots
per MiB of nursery. The driver coalesced an explicit full request with
pressure to simulate shorter limits. Limit zero means full on every crossing.

Medians of three runs with 4 MiB budgets follow. GC time sums measured
collector intervals across the run. Peak growth is the largest increase
in old occupancy over the warmed baseline sampled after a collection.

| Retained | Promoted (MiB) | GC ms, limit 0 | GC ms, limit 4 | GC ms, limit 8 | Peak growth MiB, limit 4 / 8 |
|---|---:|---:|---:|---:|---:|
| 1% | 1.44 | 20.31 | 9.35 | 8.25 | 0.20 / 0.36 |
| 10% | 14.40 | 27.66 | 16.80 | 15.53 | 2.00 / 3.60 |
| 90% | 129.54 | 95.98 | 82.59 | 82.25 | 17.99 / 32.39 |

At limit eight, mean minor/full times ranged from 0.18/0.61 ms at 1%
to 2.12/3.54 ms at 90%. Peak additional stable occupancy was 1 MiB.
The stable budget never triggered independently in this workload, so its
4 MiB starting value retains the previous sweep threshold. At 10% survival,
2, 4 and 8 MiB budgets took 15.90, 15.53 and 19.60 ms of GC time respectively.
These runs support the 4 MiB starting point for low survival. High survival
is the case to investigate for promotion-based escalation. Doubling the
limit from four to eight there bought little time for the extra memory.

The following [benchmark cases](../benchmark/bench_interpreter.cpp) gave
median CPU times of 0.425 ms for global collectible writes, 0.542 ms for
instance collectible writes and 3.950 ms for memory reclamation. These
are whole workloads on one build. They do not isolate barrier overhead.
The runner reported that it could not set thread affinity.

```sh
build-release/benchmark/bench_clovervm --benchmark_filter='BM_(GlobalCollectibleWrite|InstanceAttributeCollectibleWrite|MemoryReclamation)/100000' --benchmark_min_time=2s --benchmark_repetitions=3 --benchmark_counters_tabular=true
```

### N-body and Mandelbrot

At `5099d095` the median CPU time per invocation across ten Release
repetitions compared full collection at every crossing with generational
scheduling. The benchmark ran in both orders with verification off.

```sh
build-release/benchmark/bench_clovervm --benchmark_filter='BM_(NBody/100000|Mandelbrot/100)$' --benchmark_min_time=2s --benchmark_repetitions=5 --benchmark_counters_tabular=true --benchmark_out_format=json
```

| Case | Full collection at each crossing | Generational | CPython 3.15.2 | Generational throughput vs CPython |
|---|---:|---:|---:|---:|
| N-body/100000 | 310.88 ms | 237.56 ms | 278.72 ms | 1.173× |
| Mandelbrot/100 | 14.12 ms | 14.23 ms | 12.25 ms | 0.861× |

The common CPython baseline used ten timed batches of the same Python
functions after warmup, with eight calls per batch for N-body and 160 for
Mandelbrot. The short harness comparison counters varied between runs.
Mandelbrot reversed direction between run orders.

Before loop polling, a separate instrumented run with verification on found that
[Mandelbrot](../benchmark/mandelbrot.py) serviced one collection on return
after allocating 65,155,904 young bytes. [N-body](../benchmark/nbody.py)
serviced 244, peaking at 4,193,504 bytes between collections. The nursery
budget requests work but cannot bound allocation between polls.

### Interpreter loop safepoints

[Codegen](../src/compiler/codegen.cpp) selects polling sites explicitly.
It emits `LoopJumpIfTrue` at the repeated `while` test and `LoopJump` for
both specialized and generic `for` iteration. [Dictionary bytecode](../src/builtin_types/dict.cpp)
also polls on entry iteration and mutation restart checks, including
`LoopJumpIfFalse`. Bounded collision steps and post-rehash searches keep
ordinary branches. The displacement sign has no effect on polling.

The [interpreter](../src/runtime/interpreter.cpp) checks the pending flag
before testing the condition, including on fallthrough. The fast path
executes the branch inline. The slow path publishes the current jump PC
and accumulator, services the request and tail-calls the ordinary handler
with the repaired accumulator. A rearmed flag waits for the next poll.
This keeps [Python truth testing](../tests/test_interpreter.cpp) to one
evaluation and preserves the existing continuation. The [JIT translator](../src/jit/core_bytecode_translator.cpp)
inserts [compiled polls](jit-reference-maps.md#first-executable-poll)
before the same three branches.

Median CPU time per invocation across five repetitions in generational
Release with verification off, measured first at `f00a996d` and then at
`4dccc2e7`. The runner could not set thread affinity. Small differences
may reflect run order or noise.

| Case | Before (ms) | With loop polls (ms) | CPU time change |
|---|---:|---:|---:|
| Mandelbrot/100 | 13.858 | 10.108 | −27.1% |
| NBody/100000 | 237.336 | 237.038 | −0.1% |
| WhileLoop/100000 | 0.344 | 0.355 | +3.2% |
| ForLoop/100000 | 0.285 | 0.286 | +0.5% |
| ForLoopSlowPath/100000 | 0.611 | 0.605 | −0.9% |
| NestedForLoop/100000 | 3.895 | 3.926 | +0.8% |

```sh
build-release/benchmark/bench_clovervm --benchmark_filter='^BM_(NBody|Mandelbrot|WhileLoop|ForLoop|ForLoopSlowPath|NestedForLoop)/' --benchmark_min_time=2s --benchmark_repetitions=5 --benchmark_counters_tabular=true --benchmark_out_format=json
```

With verification enabled, a separate probe ran each benchmark twice
after warmup. It sampled young heap bytes in the safepoint callback
before collection and took differences of the VM collection count.
Mandelbrot serviced 16 and 15 collections inside the workload, peaking at
4,192,512 young bytes in both runs. N-body serviced 244 each time, peaking
at 4,192,832 bytes. Results remained 252315 and 1 respectively. These
peaks describe occupancy at serviced polls. A single iteration can still
allocate past the budget.

## Heap and root contracts

The [layout registry](native-layout-descriptors.md) describes traced slots.
[Native roots](native-rooting-policies.md) and published frame cells expose
writable references across movement.

### Evacuation

The [isolated collector and adapter](gc-collector-heap-adapter.md) exercise
forwarding, selection, strong closure and [weak repair](gc-weak-repair-units.md).
Slab mappings use 64 KiB base alignment. The first word holds the owning
[slab pointer](../src/memory/slab_allocator.h). Mask only known object starts.
Dedicated oversized mappings contain one object at the initial offset.
Interior and arbitrary pointers are outside this lookup contract.

### Tracing and lifetime

Tracing replaced deferred reference counting in every build. Strong slots
include inline caches and inverse shape transitions. Stable sweep finishes
native teardown across participating heaps before storage reuse. See the
[retirement fixtures](../tests/test_gc_real_layout_evacuation.cpp).

### Full moving collection

Full evacuation is the production baseline. The [mobility audit](https://github.com/runehol/clovervm/pull/273)
and [native re-entry audit](https://github.com/runehol/clovervm/pull/271)
cover admitted paths.

[Compilation sessions](../src/jit/compilation_session.h) require safepoint
exclusion through publication. Retaining a copy of a value cannot repair
aliases in IR constants or pending pools. Compiled safepoints require
physical root maps, writable register saves and restoration, and live
embedded metadata. Disabling ordinary tiering alone does not exclude
explicit compiled entry.

## Lean model

The [Lean project](../proofs/gc/README.md) covers strong closure,
[forwarding](../proofs/gc/copying-discovery.md),
[strong evacuation](../proofs/gc/strong-evacuation.md),
[weak repair](../proofs/gc/weak-repair.md) and young collection with
[strong](../proofs/gc/young-strong.md) and [weak](../proofs/gc/young-weak.md)
edges. Young proofs assume complete remembered coverage and stable repair
storage. They do not establish C++ store coverage or physical retirement.
