# Stable heap and weak repair gaps

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Proposed |
| Implementation | Partial. RC is the default. The tracing build sweeps on allocation pressure, explicit collection requests and shutdown. |
| Scope | Weak target lifetime, stable allocation during tracing, and safe storage reuse |
| Owning layers | The collector decides liveness and ordering. Layouts own invalidation and teardown. The allocator owns slot geometry and reuse. |
| Validated against | Stable heap and real-layout collector tests (2026-12-12) |
| Supersedes | N/A |

**First production collector (stage 8).** Full, non-generational tracing
visits weak units on reachable owners. Finish repair before native teardown
and slot reuse (item 8). Item 1 remains a known RC defect. The
[tracing cache contract](generational-copying-gc.md#inline-cache-references)
addresses it at the lifetime cutover and supersedes item 7.

**Full movement (stage 9).** Scan weak units on all reachable owners.
Repair surviving references before releasing any moving source slab.
[Items 3 and 4](#3-distinguish-stable-immortal-and-moving-storage) cover
placement and stable destinations during evacuation.

**Generational rollout (stage 10).** [Items 5 and 6](#5-cover-weak-stores-during-minor-collection)
are deferred until the runtime introduces minor collections. Only then can a
collection skip old owners, and only then do full collections need to retire
remembered records. See the [implementation plan](generational-copying-gc-implementation-plan.md#10-introduce-generational-collection).
Checked items below record isolated coverage.

- [1. Deferred RC validity-cell defect](#1-deferred-rc-validity-cell-defect)
- [x] [2. Identify dead allocated slots](#2-identify-dead-allocated-slots)
- [x] [3. Distinguish stable, immortal and moving storage](#3-distinguish-stable-immortal-and-moving-storage)
- [x] [4. Handle stable slabs acquired during evacuation](#4-handle-stable-slabs-acquired-during-evacuation)
- [ ] [5. Cover weak stores during minor collection](#5-cover-weak-stores-during-minor-collection)
- [ ] [6. Retire remembered owners during full collection](#6-retire-remembered-owners-during-full-collection)
- [7. Superseded weak cache reset](#7-superseded-weak-cache-reset)
- [x] [8. Finish native teardown before slot reuse](#8-finish-native-teardown-before-slot-reuse)

## What the single-slab test establishes

[FullPreservesStableCopyThroughSweep](../tests/test_gc_real_layout_evacuation.cpp#L354)
places a weak-only victim and a rooted owner in slots 0 and 1. The owner
points to a nursery object that points to itself. Evacuation copies it into
slot 2 and repairs both edges. A probe allocation gets slot 3 while the weak
root is pending. After late repair clears the weak root, the fixture publishes
the sweep result. Allocations get slots 0 and 3 again. Both survivors remain
intact.

The fixture drives retirement and publication explicitly.
[TracingCollector::finish()](../src/gc/tracing_collector.h#L76) completes weak repair.
[StableSpaces::sweep()](../src/gc/stable_spaces.h#L25) visits dead slots
across all participating heaps before calling
[StableHeap::apply_sweep()](../src/memory/stable_heap.cpp#L79) to publish
completed bitmaps and return empty slabs. The fixture records retirements
without running native destructors.

## 1. Deferred RC validity-cell defect

**Reproduced.** A [module-global cache](../src/import_system/module_global_cache.h#L16)
holds a raw validity-cell pointer. A module shape change
[invalidates and releases the cell](../src/builtin_types/module_object.cpp#L252).
[RC reclamation](../src/memory/heap_reclamation.cpp#L145) can retire the cell
while the code object still holds its address. The
[next cache lookup](../src/runtime/interpreter.cpp#L3551) reads the validity
flag through that pointer. Address reuse could make an obsolete guard pass.

A disposable Debug probe extended
[LoadModuleGlobalReadsModuleSlot](../tests/test_module_global.cpp#L328).
It kept the module and code object alive, populated the cache, added another
global and ran VM reclamation. The guard's refcount fell to zero. After
reclamation the cache still held the address and the tracked allocation
bitmap no longer contained it. The probe stopped before dereferencing retired
storage. A false cache hit after reuse remains untested.

**Deferred until tracing reclamation.** Leave RC cache handling unchanged.
There is no interim retain/release protocol, cache registry or reclamation
walk. The defect remains in the RC build. The RC build does not run the
safepoint marking diagnostic.

**Verify in the tracing build** from a fresh VM. Keep the code object reachable,
invalidate the guard, collect and verify that the populated entry keeps the
invalid cell alive. The next lookup must miss and observe the current binding.
After replacement or clearing, collect again and verify that an otherwise
unreachable guard can be reclaimed and reused.

## 2. Identify dead allocated slots

[SlabAllocator::stable_for_each_dead_slot](../src/memory/slab_allocator.h#L258)
visits allocated slots that the completed sweep will free. Both bitmaps
use one for free. The caller must keep padding and inactive words zero and
must never retain an unallocated slot. Debug builds assert these invariants
before the first callback and before publication. Each active word yields

```cpp
dead = ~installed_free & scratch_free;
```

The visitor receives raw slot addresses. The collector must distinguish
constructed objects from unused reservations before running teardown.
Publication remains a separate call to `stable_apply_sweep`, which counts
free slots with `std::popcount` while installing the active words.

[Allocator tests](../tests/test_heap.cpp#L283) cover existing holes, new
copies, word boundaries, partial final words, oversized slabs and invalid
bitmaps. Repeated enumeration preserves the scratch bits and allocation
behavior. The isolated collector uses this walk during retirement.

## 3. Distinguish stable, immortal and moving storage

The [CloverVM adapter](../src/gc/clover_heap_adapter.h#L166)
checks slab participation for stable objects. [Immortal construction](../src/runtime/virtual_machine.h#L409)
also sets NonMoving. Mobility alone cannot select a sweep bitmap.

**Decision.** Follow the [stage 7 alignment and backpointer plan](generational-copying-gc-implementation-plan.md#7-implement-evacuation-against-a-test-heap).
Each selected stable slab sets its participation flag and initializes its
inline scratch bitmap. End participation before pool return. Keep
[EvacuationSources](../src/gc/evacuation_sources.h) responsible for selected
moving sources. Immortal owners need outgoing reference repair even though
their storage survives.

**Verified in isolation.** The [full collection fixture](../tests/test_gc_real_layout_evacuation.cpp#L549)
reaches a cycle of immortal owners from a strong root. Each owner is scanned
once, the outgoing edge is repaired and the weak alias survives. A weak-only
stable target dies. The [minor fixture](../tests/test_gc_real_layout_evacuation.cpp#L169)
preserves a weak-only uncollected stable target. Production root coverage
remains open.

## 4. Handle stable slabs acquired during evacuation

The [multi-slab fixture](../tests/test_gc_real_layout_evacuation.cpp#L445)
fills an existing hole and copies a cycle into a fresh size-class slab and
a dedicated oversized mapping. Selected slabs use inline marks. Copies on
fresh slabs are queued once when forwarding is installed. Sweep preserves
their installed allocation state without an acquisition callback.

The fixture checks the repaired weak alias and cycle after source disposal,
then allocates from the fresh slab's tail. A second collection without roots
clears the weak alias, retires all five remaining objects and empties the heap.

## 5. Cover weak stores during minor collection

The [accepted young protocol](../proofs/gc/young-weak.md) records an old
owner on either a strong or weak store to a young target. A weak-only store
must trigger inspection without keeping the target alive. The runtime store
paths are still unwired.

**Decision.** Keep one remembered-owner set. Record stores to
`Shape::previous_shape` as weak edges. Under tracing, cache population and
replacement are strong stores by the owning `CodeObject`.

**Close when** remembered coverage agrees with an exhaustive scan. Across
successive minors, clear a weak-only predecessor, repair one kept alive by
another root and preserve a young target reachable only through a live cache.

## 6. Retire remembered owners during full collection

[clear_after_collection()](../src/gc/remembered_set.cpp#L82) writes each
owner's header. Its minor-collection contract requires valid, unforwarded
owners. Full collection may destroy a stable owner or forward a moving one.

**Decision.** Define when full collection can discard old records and reset
surviving membership flags. Preserve any information needed for tracing before
dropping records. Never follow an old record into reused storage.

**Close when** a full collection handles a dead stable owner, a surviving
stable owner and a forwarded owner together. Reuse the dead slot and verify
that subsequent young stores are recorded exactly once.

## 7. Superseded weak cache reset

The isolated [cache repair callback](../src/bytecode/code_object.cpp#L282)
can drop an expanded-call plan when a guard dies. In the tracing build a populated
cache keeps the guard live. Remove cache-specific weak callbacks at cutover.
Plan cleanup remains part of replacement, clearing and owner teardown.
Retain the generic [weak repair protocol](gc-weak-repair-units.md) for shape
predecessors and future weak layouts.

## 8. Finish native teardown before slot reuse

The [native teardown fixture](../tests/test_gc_real_layout_evacuation.cpp#L632)
and [VM shutdown](../src/runtime/virtual_machine.cpp#L647) share
[`destroy_stable_object`](../src/gc/clover_heap_adapter.h). It calls the
layout's native destructor when present. Destruction order follows slab
iteration, so destructors must tolerate managed peers that have already
been destroyed. Shutdown starts with no marks and retires every allocation.

The fixture checks that weak repair precedes retirement and that each dead
slot is visited exactly once across two heaps. A dead cycle spans a regular
slab and a dedicated oversized mapping. Both remain active through the last
retirement. The surviving `CodeObject` keeps its resources while its dead
neighbor's slot becomes reusable after publication. In the RC build, native
containers release children outside the swept heaps into the zero-count table.

At a committed safepoint, a requested collection uses the same sweep after
weak repair. The [VM tests](../tests/test_gc_mark_phase.cpp) check that a
rooted cycle spanning two heaps survives and that dropping its root makes
both slots reusable on the next collection. Bare polls never sweep.

Python-visible weakref callbacks, finalizers and resurrection require separate
semantics. The internal cache and shape protocol does not settle them.
