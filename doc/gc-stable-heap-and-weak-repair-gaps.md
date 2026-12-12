# Stable heap and weak repair gaps

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Proposed |
| Implementation | Partial. The VM uses deferred reference counting. Stable evacuation and sweep ordering are exercised in isolation. |
| Scope | Weak target lifetime, stable allocation during tracing, and safe storage reuse |
| Owning layers | The collector decides liveness and ordering. Layouts own invalidation and teardown. The allocator owns slot geometry and reuse. |
| Validated against | `96b08b60` (2026-12-12) |
| Supersedes | N/A |

**Item 3 starts with aligned slab mappings.** Item 1 remains a known RC
defect. The [tracing cache contract](generational-copying-gc.md#inline-cache-references)
defers its resolution to the lifetime cutover and supersedes item 7.
The remaining checklist supports the [implementation plan](generational-copying-gc-implementation-plan.md).
No production stage advances by completing an isolated test.

- [1. Deferred RC validity-cell defect](#1-deferred-rc-validity-cell-defect)
- [x] [2. Identify dead allocated slots](#2-identify-dead-allocated-slots)
- [ ] [3. Distinguish stable, immortal and moving storage](#3-distinguish-stable-immortal-and-moving-storage)
- [ ] [4. Handle stable slabs acquired during evacuation](#4-handle-stable-slabs-acquired-during-evacuation)
- [ ] [5. Cover weak stores during minor collection](#5-cover-weak-stores-during-minor-collection)
- [ ] [6. Retire remembered owners during full collection](#6-retire-remembered-owners-during-full-collection)
- [7. Superseded weak cache reset](#7-superseded-weak-cache-reset)
- [ ] [8. Finish native teardown before slot reuse](#8-finish-native-teardown-before-slot-reuse)

## What the single-slab test establishes

[FullPreservesStableCopyThroughSweep](../tests/test_gc_real_layout_evacuation.cpp#L427)
places a weak-only victim and a rooted owner in slots 0 and 1. The owner
points to a nursery object that points to itself. Evacuation copies it into
slot 2 and repairs both edges. A probe allocation gets slot 3 while the weak
root is pending. After late repair clears the weak root, the fixture publishes
the sweep result. Allocations get slots 0 and 3 again. Both survivors remain
intact.

The fixture drives retirement and publication explicitly.
[Evacuation::finish()](../src/gc/evacuation.h#L78) completes weak repair.
[StableHeap::apply_sweep()](../src/memory/stable_heap.cpp#L66) installs
completed bitmaps and can immediately return empty slabs to the pool.
Neither operation discovers dead objects requiring native destruction.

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
walk. The defect remains in RC mode. Do not follow potentially stale cache
pointers in the read-only RC verifier.

**Verify in tracing mode** from a fresh VM. Keep the code object reachable,
invalidate the guard, collect and verify that the populated entry keeps the
invalid cell alive. The next lookup must miss and observe the current binding.
After replacement or clearing, collect again and verify that an otherwise
unreachable guard can be reclaimed and reused.

## 2. Identify dead allocated slots

[SlabAllocator::stable_for_each_dead_slot](../src/memory/slab_allocator.h#L201)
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

[Allocator tests](../tests/test_heap.cpp#L235) cover existing holes, new
copies, word boundaries, partial final words, oversized slabs and invalid
bitmaps. Repeated enumeration preserves the scratch bits and allocation
behavior. Collector integration remains open.

## 3. Distinguish stable, immortal and moving storage

The [full test adapter](../tests/test_gc_real_layout_evacuation.cpp#L141)
selects every NonMoving object. [Immortal construction](../src/runtime/virtual_machine.h#L414)
also sets NonMoving. Mobility alone cannot select a sweep bitmap.

**Decision.** Follow the [stage 7 alignment and backpointer plan](generational-copying-gc-implementation-plan.md#7-implement-evacuation-against-a-test-heap).
A selected stable slab borrows a collector-owned scratch bitmap through
`SlabAllocator::collection_data`. Clear it before pool return or scratch
destruction. Keep [EvacuationSpaces](../src/gc/evacuation_spaces.h) responsible for selected
moving sources. Immortal owners need outgoing reference repair even though
their storage survives.

**Close when** a full collection preserves a weak reference to an immortal,
clears one to an unreachable stable object, and repairs an immortal owner's
strong edge to a moving survivor. A minor collection must preserve an
uncollected stable target.

## 4. Handle stable slabs acquired during evacuation

An initial slab snapshot misses later mappings. Today's sweep asks for a
bitmap for **every current slab**, including oversized allocations. A missing
entry cannot safely mean all-free.

**Decision.** Revisit the participating heaps at sweep. Preserve installed
occupancy for new slabs with null `collection_data` and skip bitmap
publication for them. No acquisition callback is needed. Enqueue and scan
every fresh copy exactly once. Growth must preserve outstanding scratch references.
Copies placed into selected slabs need both allocation and survivor bits
updated.

**Close when** one collection fills an existing hole, grows into another slab
and allocates an oversized survivor. Verify outgoing edges, weak aliases and
occupancy after sweep, then collect again with some roots removed.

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
can drop an expanded-call plan when a guard dies. In tracing mode a populated
cache keeps the guard live. Remove cache-specific weak callbacks at cutover.
Plan cleanup remains part of replacement, clearing and owner teardown.
Retain the generic [weak repair protocol](gc-weak-repair-units.md) for shape
predecessors and future weak layouts.

## 8. Finish native teardown before slot reuse

The raw fixture discards bytes. Real stable objects such as
[Shape](../src/object_model/shape.cpp#L55) own native resources. Destroying
those resources can itself release managed references.

**Decision.** Define a collection-wide retirement boundary. The proposed
order is strong closure, late weak repair, retirement of obsolete metadata,
native teardown of all dead allocations, then bitmap publication and slab
return. Any index borrowing a slab must stop using it before return.
Keep managed-edge release under the active lifetime authority.

**Close when** cross-slab cycles, a partially live slab and an empty oversized
slab demonstrate exactly-once teardown. Verify that weak units are repaired
before teardown and that no dead slot or mapping is reused during teardown.

Python-visible weakref callbacks, finalizers and resurrection require separate
semantics. The internal cache and shape protocol does not settle them.
