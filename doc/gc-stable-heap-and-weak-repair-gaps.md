# Stable heap and weak repair gaps

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Proposed |
| Implementation | Partial. The VM uses deferred reference counting. Stable evacuation and sweep ordering are exercised in isolation. |
| Scope | Weak target lifetime, stable allocation during tracing, and safe storage reuse |
| Owning layers | The collector decides liveness and ordering. Layouts own invalidation and teardown. The allocator owns slot geometry and reuse. |
| Validated against | Isolated fixtures through `1ee26bd2` (2026-12-12) |
| Supersedes | N/A |

**First production collector (stage 8).** Full, non-generational tracing
visits weak units on reachable owners. Finish repair before native teardown
and slot reuse (item 8). Item 1 remains a known RC defect. The
[tracing cache contract](generational-copying-gc.md#inline-cache-references)
addresses it at the lifetime cutover and supersedes item 7.

**Generational rollout (stage 9).** [Items 5 and 6](#5-cover-weak-stores-during-minor-collection)
are deferred until the runtime introduces minor collections. Only then can a
collection skip old owners, and only then do full collections need to retire
remembered records. See the [implementation plan](generational-copying-gc-implementation-plan.md#9-enable-restricted-production-movement).
Checked items below record isolated coverage.

- [1. Deferred RC validity-cell defect](#1-deferred-rc-validity-cell-defect)
- [x] [2. Identify dead allocated slots](#2-identify-dead-allocated-slots)
- [x] [3. Distinguish stable, immortal and moving storage](#3-distinguish-stable-immortal-and-moving-storage)
- [x] [4. Handle stable slabs acquired during evacuation](#4-handle-stable-slabs-acquired-during-evacuation)
- [ ] [5. Cover weak stores during minor collection](#5-cover-weak-stores-during-minor-collection)
- [ ] [6. Retire remembered owners during full collection](#6-retire-remembered-owners-during-full-collection)
- [7. Superseded weak cache reset](#7-superseded-weak-cache-reset)
- [ ] [8. Finish native teardown before slot reuse](#8-finish-native-teardown-before-slot-reuse)

## What the single-slab test establishes

[FullPreservesStableCopyThroughSweep](../tests/test_gc_real_layout_evacuation.cpp#L354)
places a weak-only victim and a rooted owner in slots 0 and 1. The owner
points to a nursery object that points to itself. Evacuation copies it into
slot 2 and repairs both edges. A probe allocation gets slot 3 while the weak
root is pending. After late repair clears the weak root, the fixture publishes
the sweep result. Allocations get slots 0 and 3 again. Both survivors remain
intact.

The fixture drives retirement and publication explicitly.
[Evacuation::finish()](../src/gc/evacuation.h#L78) completes weak repair.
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
walk. The defect remains in the RC build. Do not follow potentially stale cache
pointers in the read-only RC verifier.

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
[EvacuationSpaces](../src/gc/evacuation_spaces.h) responsible for selected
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

The [native teardown fixture](../tests/test_gc_real_layout_evacuation.cpp#L627)
destroys real `Shape` and `CodeObject` resources after weak repair. It checks
that a survivor keeps its resources, a freed slot can be reused and children
released by native containers enter the RC zero-count table. Those children
are outside the swept heap. This verifies isolated ordering only.

**Decision.** Use a collection-wide retirement boundary. Complete strong
closure and late weak repair, retire obsolete metadata, then finish native
teardown of all dead allocations before bitmap publication and slab return.
Stop using borrowed slab pointers before return. Keep managed-edge release
under the active lifetime authority.

**Close when** cross-slab cycles, a partially live slab and an empty oversized
slab demonstrate exactly-once teardown. Verify that weak units are repaired
before teardown and that no dead slot or mapping is reused during teardown.

Python-visible weakref callbacks, finalizers and resurrection require separate
semantics. The internal cache and shape protocol does not settle them.
