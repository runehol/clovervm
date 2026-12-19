# Generational Copying GC Implementation Plan

| Field | Value |
|---|---|
| Document type | Implementation plan |
| Status | Accepted |
| Implementation | Partial |
| Scope | Collection scheduling, remembered coverage and the transition from full moving GC to generational GC |
| Owning layers | Allocators report pressure, the GC policy selects work, the VM manages spaces and the collector repairs references |
| Validated against | Stage 10b runtime at `07e8b9e8` (2026-12-19) |
| Supersedes | N/A |

## Current Stopping Point and Forward Route

**Generational builds can run explicit VM minors.** Use
`vm.request_collection(CollectionKind::Minor)` to request one at the next
committed safepoint. Pressure and explicit full requests take precedence.
Ordinary builds, Python `gc.collect()` and forced reclamation still use full
collections. The next step is to implement
[pressure accounting and collection statistics](#10b1-pressure-accounting-and-collection-statistics)
before automatic scheduling.

| Already in the VM | Evidence |
|---|---|
| Full moving GC evacuates all young heaps and replaces the old heap. It sweeps stable storage. | [VM orchestration](../src/runtime/virtual_machine.cpp), [full collection tests](../tests/test_gc_mark_phase.cpp) |
| 50 of 54 layouts start movable. `CodeObject`, `JitCodeObject`, `Shape` and `HandleChunk` stay stable. Immortal allocation is separate. | [Layout registry](../src/memory/native_layout_registry.h), [placement contract](generational-copying-gc.md#heap-spaces-and-movement-policy) |
| With `CLOVERVM_ENABLE_GENERATIONAL_GC` enabled, construction and pre-store barriers record owners. VM-owned sets survive thread exit. Full collection and teardown retire records before invalidating headers. The flag defaults to off. | [PR #287](https://github.com/runehol/clovervm/pull/287), [barriers](../src/gc/write_barrier.h), [VM lifetime tests](../tests/test_thread_state.cpp) |
| Inverse shape transitions are strong. Callback-free Python weak references use weak repair. | [Shape ownership](generational-copying-gc.md#shape-transition-ownership), [WeakReference](../src/builtin_types/weak_reference.h), [Python lifetime tests](../tests/python/test_weakref.py) |
| Young and stable heaps share a 4 MiB budget. Budget crossings post `AllocationPressure`. Nonnegative `gc.collect` calls and forced reclamation post `ExplicitFullCollection`. | [Allocation pressure](../src/memory/allocation_pressure.h), [gc module](../src/runtime/gc_module.cpp), [request tests](../tests/test_thread_state.cpp) |

[Isolated minors](../tests/test_gc_real_layout_evacuation.cpp) already exercise
young-only selection, promotion, remembered owners and repeated collection.
Their declared fixtures cannot establish coverage of all VM stores. The
[full collector](#9-enable-full-moving-collection) remains the reference.

## 10. Introduce Generational Collection

### 10a. Centralize collection requests

- [x] Introduce the policy, request reasons and explicit VM API. Migrate all
  callers, including test helpers. Keep a single shared budget and full-only
  execution in both builds for this slice.
- [x] Separate root enumeration and nursery retirement from full collection.
  Verify unchanged full collection, bare polls and forced reclamation.

#### From allocation to a pending request

Bind each heap to its counter at construction. The allocator reports capacity
acquired. Only the policy decides whether a pressure event warrants a full
collection. Use the existing [safepoint action flags](../src/memory/safepoint_requests.h)
for reasons and a separate enum for the selected operation.

Stage 10a introduced a single `AllocationPressure` action for the shared counter.
The VM records explicit minor and full requests separately. Stage 10b
selects a minor only for an explicit minor alone in generational builds.
A bare poll selects no collection in either build. The following
target interface splits the pressure action in 10c.

```cpp
enum class SafepointAction : uint8_t
{
    NurseryPressure,
    StablePressure,
    ExplicitMinorCollection,
    ExplicitFullCollection,
    Count
};

enum class CollectionKind : uint8_t
{
    Minor,
    Full
};
```

Give `AllocationPressure` a fixed action alongside its existing request
reference and budget. Keep the threshold check inline in the header.

```cpp
void account(uint64_t bytes)
{
    uint64_t before = allocated_.fetch_add(bytes, std::memory_order_relaxed);
    if(unlikely(before < budget_ && bytes >= budget_ - before))
        requests_.request(action_);
}
```

Charge mutator slab acquisitions once, including cached and oversized mappings.
Keep expansion charges in [BumpHeap](../src/memory/bump_heap.cpp),
[StableSizeClass](../src/memory/stable_size_class.cpp) and
[StableHeap](../src/memory/stable_heap.cpp). An allocation within an existing
slab adds no pressure. Old and immortal heaps have no pressure counter. A zero
budget disables requests. Only the crossing charge posts an action.

The VM constructs `SafepointRequests` before `gc::CollectionPolicy` and
the policy before the heaps that borrow its counters. The [policy](../src/gc/collection_policy.h)
records statistics in 10b.1 and gains a second pressure counter in 10c.
The target interface for generational scheduling is shown below.

```cpp
class CollectionPolicy
{
public:
    explicit CollectionPolicy(SafepointRequests &requests);

    AllocationPressure &nursery_pressure();
    AllocationPressure &stable_pressure();
    std::optional<CollectionKind> select(const SafepointRequests &requests) const;
    void completed(const CollectionSample &sample);
    const CollectionStatistics &statistics() const;

private:
    AllocationPressure nursery_;
    AllocationPressure stable_;
    CollectionStatistics statistics_;
    size_t minors_since_full_ = 0;
};
```

Until automatic scheduling is enabled, both accessors return the same
counter and crossing it requires a full collection. Reset that shared
counter only on full collection, including during explicit minor tests.
Keep that binding in full-only builds. With automatic scheduling, bind young
heaps to `nursery_` and stable heaps to `stable_` across all threads. Preserve
bindings when rebuilding cursors. Configure budgets and reset counters
only while mutators are quiescent.

#### Explicit requests and safepoints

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
either collector runs. Stage 10b calls `completed_full()` only on the full
path. Stage 10b.1 replaces it with one `completed(sample)` call per collection.

Keep minor dispatch out of full-only builds. A bare poll returns
`std::nullopt` from selection and leaves budgets and heaps intact. Clear
served actions before rearming forced collection. Resume from the repaired
published accumulator and frame cells. An explicit Python request is serviced
on the intrinsic return before Python resumes.

#### Selection and completion

**An explicit minor alone always runs a minor**, even at the minor limit.
Check the limit only when nursery pressure is pending. A separate full
request or pressure that requires a full collection at the same poll
subsumes the minor request.

Apply the following rules in order once automatic scheduling is enabled.

| Pending work | Selected operation |
|---|---|
| Explicit full or stable pressure | Full |
| Nursery pressure with `minors_since_full_ >= minor_limit` | Full |
| Nursery pressure below the limit or explicit minor | Minor |
| No collection reason | None |

Count completed collections, never request postings. A minor resets nursery
pressure and increments the count. Preserve all stable charges across minors
so nursery activity cannot starve stable sweep. A full resets both counters
and the count. Reset after rebuilding live nursery cursors. Stage 10b.1
excludes replacement slabs from pressure at acquisition.

Test threshold crossing, concurrent charges, disabled budgets, request
coalescing in both orders, explicit minor at the limit, coincident pressure,
bare polls and rearming. Extend [heap tests](../tests/test_heap.cpp),
[request tests](../tests/test_thread_state.cpp) and
[committed poll tests](../tests/test_gc_mark_phase.cpp). Test the selection
rules independently before routing real VM minors.

### Remembered coverage prerequisite

#### 10a.1. Verify transitively through weak references

The [verifier](../src/gc/remembered_set_verifier.h) uses its own
[graph traversal](../src/gc/graph_marker.h) before reset or forwarding.
Follow strong and weak edges from ordinary roots. A weakly reachable old
instance can survive a minor and expose a young child after resumption.
Check that edge even when the instance has no strong path from the roots.
Remembered entries supply membership evidence only. Disconnected garbage
is outside this traversal.

- [x] Run the [verifier regressions](../tests/test_gc_remembered_set_verifier.cpp)
  for missing stores behind weak edges, mixed cycles and unchanged weak
  liveness. Verify that the ordinary mark-only adapter stays strong-only.
- [ ] Compare recorded owners with the independent traversal of reachable
  old, stable and immortal owners at committed safepoints. Fix missing stores
  and retain regressions.
- [ ] Verify repeated writes, overwritten edges, aliases, constructor
  publication, thread exit, dead and forwarded owners, storage reuse and
  recording again after reset. Include backings, bulk copies, class and shape
  updates, strong cache entries, overflow handle chunks and admitted generated
  stores. Measure hot store paths.

Require every owner with a strong **or weak** young edge to appear in the
union of VM sets. Extra owners are legal. Inspect weak edges without retaining
or clearing their targets. Use [barrier tests](../tests/test_gc_write_barrier.cpp)
and [remembered-set tests](../tests/test_gc_remembered_set.cpp) alongside the
runtime comparison. A static check alone cannot establish coverage.

A freshly allocated `WeakReference` can move with its target. Its target
cannot be reassigned by the mutator. Immediate promotion can therefore leave
no old-to-young weak store in an ordinary Python test. Keep independent
weak-only and strongly aliased young-target fixtures.

### 10b. Execute an explicit VM minor

The [VM minor tests](../tests/test_gc_minor_collection.cpp) exercise
10a routing with remembered owners. Keep pressure, forced
reclamation and Python calls full-only during this slice. Reuse the existing
cursor rebuild and shared pressure counter. Isolate explicit minor tests
from incidental pressure. Replacement-slab accounting belongs to 10b.1.

- [x] Enable explicit C++ minor requests in generational builds. Exercise
  both collector paths through committed safepoints and observe the actual
  choice, including coalesced requests.
- [x] Verify successive minors interleaved with full collections, weak repair,
  aliasing, heap lifetime and retirement against equivalent full runs.

Keep separate VM orchestration functions. Share `visit_collection_roots`
and `reset_young_heaps`. Keep the
[tracing collector](../src/gc/tracing_collector.h) independent of scheduling.
The [adapter](../src/gc/clover_heap_adapter.h) defines which targets participate.

| Phase | `run_minor_collection()` | `run_full_collection()` |
|---|---|---|
| Freeze sources | All young heaps, including retired threads' heaps | All young heaps and current old heap |
| Select destinations | Append to current old heap, no stable selection | Fresh old heap, select all stable heaps for sweep |
| Before first root | Keep all remembered sets intact | Reset every set while recorded headers are still valid and unforwarded |
| Seed traversal | Add roots and call `add_remembered_owner` for each recorded owner | Add roots only |
| Finish | Promote all young survivors immediately, drain strong work and finish weak repair, then reset sets | Evacuate movable survivors, trace reachable stable and immortal owners and finish weak repair |
| Before storage reuse | Notify the trace observer, skip stable sweep | Notify the trace observer, destroy dead stable objects and publish free slots |
| Retire | Drop source index and borrows, keep the old heap | Drop source index and borrows, replace old heap |

Enumerate the published accumulator and code, managed frames, native roots,
thread and VM persistent cells and canonical builtin classes. A root pointing
at an unselected stable object does not scan its fields in a minor. Its
young edges require remembered coverage, including handles stored in stable
overflow chunks. Include the immortal set and sets retained after thread exit.

Both paths keep source mappings valid through weak repair. After dropping
all borrows, release every young heap's slabs and rebuild cursors only for
live threads, preserving heap addresses. Collector allocation failure after
forwarding starts is fatal. Never resume a partially rewritten heap.

Compare identity, sharing, rewritten slots and weak results. An unswept old
owner can retain a young target longer than a full trace would. Include a
subsequent full collection to distinguish conservative retention from a leak.

### 10b.1. Pressure accounting and collection statistics

Known limitation of explicit VM minors until this slice lands. The
[bump heap constructor](../src/memory/bump_heap.cpp) charges the first
slab for each rebuilt nursery cursor. If that charge crosses the shared
threshold during a minor, clearing the serviced safepoint actions can lose
the new request. The counter then stays above the threshold and subsequent
charges cannot trigger another crossing.

Follow the [accounting contract](generational-copying-gc.md#stage-10b1-accounting-contract)
in three commits. Keep the shared 4 MiB slab budget and existing collection
selection. Statistics are always on in both builds. Leave automatic scheduling,
adaptive limits and Python-visible statistics outside this stage.

#### 10b.1a. Correct pressure accounting

- [ ] In [VM safepoint completion](../src/runtime/virtual_machine.cpp),
  select work and clear the serviced actions before collector work while
  requesters are quiescent. Preserve later requests and forced rearming.
- [ ] Release all young slabs, then call `BumpHeap::reset_after_collection()`
  on live heaps. Skip only the replacement slab charge. Preserve the shared
  counter through minors and reset on full completion.
- [ ] In [VM minor tests](../tests/test_gc_minor_collection.cpp), start one
  slab below the threshold with one and multiple live threads. Repeated
  empty minors must leave stable charges intact and post no pressure.
  The next real expansion must trigger a full collection. Verify a new
  request posted during collection survives until the next poll. Cover
  new-thread charges, disabled budgets and rearming in
  [request tests](../tests/test_thread_state.cpp).

#### 10b.1b. Measure heap occupancy

- [ ] Promote `BumpHeap::bytes_reserved_for_testing()` to `bytes_used()`
  and migrate callers. Keep the bump allocation fast path unchanged.
- [ ] Add cumulative allocated and retired stride bytes to each stable heap.
  Derive occupancy by subtraction. Account for dead slots during sweep
  before returning empty slabs. Keep one local increment per allocation.
- [ ] Extend [heap tests](../tests/test_heap.cpp) with alignment, slab
  rollover, oversized allocations, stable size classes, partial and empty
  sweeps and hole reuse. Cross-check occupancy against the stable bitmaps.

#### 10b.1c. Record collection samples

- [ ] Define [CollectionSample and CollectionStatistics](generational-copying-gc.md#collection-samples)
  in `src/gc/collection_statistics.h`. Give the policy bounded totals overall
  and by kind, plus the latest sample. Route both paths through
  `completed(sample)`. Keep the pressure rules from 10b.1a.
- [ ] At VM collection entry, snapshot allocation across live and retired
  heaps. Measure mutator and collector intervals separately. Exclude
  verification and test observers. Record promotions from old heap growth
  on minors and young-source copies on full collections. Sample occupancy
  after retirement and sweep.
- [ ] Check exact byte totals across minors interleaved with full collections.
  Include shared survivors, dead young objects, old survivors copied again,
  retired threads, stable reuse and empty collections. Verify bare polls
  produce no samples and coalesced requests produce one. Check duration
  aggregation with deterministic samples, independent of machine speed.
  Verify full-only builds and zero budgets still record every collection.

### 10c. Enable generational scheduling

- [ ] Activate separate pressure budgets and the selection table in
  generational builds. Measure pauses, promotion volume, stable retention,
  old heap growth and store cost. Choose budgets and the initial minor limit
  from those measurements. Keep thresholds in the policy.
- [ ] Enable Python generation selection and verify the intrinsic return
  boundary, live aliases and weak-only cycles in both builds.

Keep the existing integer validation, negative no-request behavior and zero
return value. In generational mode, `gc.collect(0)` requests a minor.
`gc.collect()` defaults to generation 2 and every positive generation requests
a full collection. Full-only builds continue to collect fully for every
nonnegative argument. Update the intrinsic docstring and
[Python tests](../tests/python/test_gc.py) together. Promote a cycle first,
drop its strong roots and check that an explicit minor leaves the old cycle
alone while a subsequent full clears its weak reference. Isolate this test
from independent pressure requests.

A count is the initial policy. Consider promotion or growth-based thresholds
only after measurement. The allocator and collector interfaces stay the same.

## Completed foundations and remaining audits

Stages 1–6 established [layout enumeration](native-layout-descriptors.md),
[writable native roots](native-rooting-policies.md), published frame cells,
generation metadata and observable tracing. The following contracts remain
in force when extending the collector.

### 7. Implement Evacuation Against a Test Heap

The [isolated collector and adapter](gc-collector-heap-adapter.md) exercise
forwarding, selection, strong closure and [weak repair](gc-weak-repair-units.md).
Slab mappings use 64 KiB base alignment. The first word holds the owning
[slab pointer](../src/memory/slab_allocator.h). Mask only known object starts.
Dedicated oversized mappings contain one object at the initial offset.
Interior and arbitrary pointers are outside this lookup contract.

### 8. Transfer Lifetime Authority to Tracing

Tracing replaced deferred reference counting in every build. Strong slots
include inline caches and inverse shape transitions. Stable sweep finishes
native teardown across participating heaps before storage reuse. See the
[retirement fixtures](../tests/test_gc_real_layout_evacuation.cpp).

### 9. Enable Full Moving Collection

Full evacuation is the production baseline. The [mobility audit](https://github.com/runehol/clovervm/pull/273)
and [native re-entry audit](https://github.com/runehol/clovervm/pull/271)
cover admitted paths. Keep these follow-ups open.

- [ ] Extend forced movement with source poisoning and deliberate address
  reuse. Check identity, existing-key lookup, sharing and callback reloads.
- [ ] Audit [compilation sessions](../src/jit/compilation_session.h) through
  publication and replace the general pinning assumption in
  `retain_and_pin_value()`. Prove safepoint exclusion or register writable
  compiler roots, reload aliases and force collection during compilation.
  Retaining a copy alone cannot repair IR constants and pending pools.
- [ ] Before admitting further compiled safepoints, verify physical root maps,
  writable register saves, restoration and embedded metadata lifetime. Preserve
  the no-safepoint transition contract. Disabling ordinary tiering alone does
  not exclude explicit compiled entry.

### 11. Expand Coverage and Retire Transitional Machinery

- [ ] Audit each new layout or execution path for writable aliases, native
  lifetime, weak units and barrier coverage. Before admitting byte copying,
  check trivial copyability, variable tails, extents and address dependencies.
  Raw exports require a live, address-stable allocation for the whole borrow.

Defer capacity shrinking, finer remembered entries and barrier specialization
until measurements justify them.

## Lean Model and Proof Obligations

The [Lean project](../proofs/gc/README.md) covers strong closure,
[forwarding](../proofs/gc/copying-discovery.md),
[strong evacuation](../proofs/gc/strong-evacuation.md),
[weak repair](../proofs/gc/weak-repair.md) and young collection with
[strong](../proofs/gc/young-strong.md) and [weak](../proofs/gc/young-weak.md)
edges. Young proofs assume complete remembered coverage and stable repair
storage. They do not establish C++ store coverage or physical retirement.

- [ ] Prove barrier coverage across stores and repeated collections.
- [ ] Extend weak-unit proofs for new ownership or callback contracts as needed.
- [ ] Extend executable comparisons with the [C++ fixtures](../tests/gc_differential)
  over generated heaps and mutations, preserving failures during shrinking.
  Differential agreement does not prove C++ refinement.
