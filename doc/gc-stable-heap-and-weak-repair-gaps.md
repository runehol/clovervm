# Stable heap and weak repair gaps

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Proposed |
| Implementation | Minor and full collections repair weak references. Only full collections sweep stable storage. |
| Scope | Weak target lifetime, stable allocation during tracing, and safe storage reuse |
| Owning layers | The collector decides liveness and ordering. Layouts own invalidation and teardown. The allocator owns slot geometry and reuse. |
| Validated against | Stable heap and real-layout tests (2026-12-12), VM minors at `b47c67f1` |
| Supersedes | N/A |

**First production collector (stage 8).** Full, non-generational tracing
visits weak units on reachable owners. Finish repair before native teardown
and slot reuse (item 8). Item 1 records the former RC defect. The
[tracing cache contract](generational-copying-gc.md#inline-cache-references)
closes it and supersedes item 7.

**Full evacuation (stage 9).** Scan weak units on all reachable
owners and repair surviving references before releasing moving source slabs.
[Items 3 and 4](#3-distinguish-stable-immortal-and-moving-storage) cover
placement and stable destinations during evacuation.

**Remembered sets.** Full collection retires remembered records before
root discovery. Minor collection retains records through weak repair.
See [remembered-set verification](generational-copying-gc-implementation.md#remembered-set-verification).
Checked items below record isolated coverage.

- [x] [1. Deferred RC validity-cell defect](#1-deferred-rc-validity-cell-defect)
- [x] [2. Identify dead allocated slots](#2-identify-dead-allocated-slots)
- [x] [3. Distinguish stable, immortal and moving storage](#3-distinguish-stable-immortal-and-moving-storage)
- [x] [4. Handle stable slabs acquired during evacuation](#4-handle-stable-slabs-acquired-during-evacuation)
- [ ] [5. Cover weak stores during minor collection](#5-cover-weak-stores-during-minor-collection)
- [x] [6. Retire remembered owners during full collection](#6-retire-remembered-owners-during-full-collection)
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

**Reproduced under the retired RC collector.** A [module-global cache](../src/import_system/module_global_cache.h#L16)
holds a raw validity-cell pointer. A module shape change
[invalidates and releases the cell](../src/builtin_types/module_object.cpp#L252).
RC reclamation could retire the cell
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

**Closed by stable tracing.** The [cache retention tests](../tests/test_gc_mark_phase.cpp)
cover strong cache references and reuse after clearing. Invalidating a guard
changes cache lookup semantics while the cache still keeps its target alive.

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

**Decision.** Follow the [slab alignment and backpointer contract](generational-copying-gc-implementation.md#evacuation).
Each selected stable slab sets its participation flag and initializes its
inline scratch bitmap. End participation before pool return. Keep
[EvacuationSources](../src/gc/evacuation_sources.h) responsible for selected
moving sources. Immortal owners need outgoing reference repair even though
their storage survives.

**Verified in isolation.** The [full collection fixture](../tests/test_gc_real_layout_evacuation.cpp#L549)
reaches a cycle of immortal owners from a strong root. Each owner is scanned
once, the outgoing edge is repaired and the weak alias survives. A weak-only
stable target dies. The [minor fixture](../tests/test_gc_real_layout_evacuation.cpp#L169)
preserves a weak-only uncollected stable target. The [VM fixtures](../tests/test_gc_minor_collection.cpp) also cover
stable overflow slots, immortal owners and retired thread records.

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
must trigger inspection without keeping the target alive.

**Decision.** Keep one remembered-owner set. Shape transitions are
strong. Under tracing, cache population and
replacement are strong stores by the owning `CodeObject`.

**Close when** remembered coverage agrees with an exhaustive scan. Across
successive minors, clear a weak-only target, repair one kept alive by
another root and preserve a young target reachable only through a live cache.

The callback-free `WeakReference` initializes its weak target before
publication and has no mutator setter. [VM minor tests](../tests/test_gc_minor_collection.cpp)
exercise weak-only death on a remembered immortal owner, forwarding of a
rooted target, an old owner reachable through a weak reference and call
targets held only by a cache. The [verifier](../tests/test_gc_remembered_set_verifier.cpp)
checks remembered membership through weak edges without changing liveness.
Its walk starts at roots. It cannot establish exhaustive coverage of
disconnected owners.

## 6. Retire remembered owners during full collection

[`RememberedSet::reset()`](../src/gc/remembered_set.cpp) writes each owner's
header. The [VM](../src/runtime/virtual_machine.cpp) resets all sets, including
those of retired threads, before the first full root can forward an owner.
The same reset precedes stable sweep at shutdown and during bootstrap cleanup.

The [VM fixture](../tests/test_thread_state.cpp) seeds records directly for
a dead stable owner, a surviving stable owner and a forwarded owner. It checks
that repeated young stores to the reused slot yield one record.

## 7. Superseded weak cache reset

A populated cache keeps its guard live. Code objects no longer publish weak cache units.
Plan cleanup remains part of replacement, clearing and owner teardown.
The movable `WeakReference` uses the generic [weak repair protocol](gc-weak-repair-units.md) for its referent.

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
neighbor's slot becomes reusable after publication.

At a committed safepoint, a full collection uses the same sweep after
weak repair. The [VM tests](../tests/test_gc_mark_phase.cpp) check that a
rooted cycle spanning two heaps survives and that dropping its root makes
both slots reusable on the next full collection. Bare polls never sweep.

Python-visible weakref callbacks, finalizers and resurrection require separate
semantics. The internal cache and shape protocol does not settle them.
