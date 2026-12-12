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

Start with **1**. It is a reproduced defect in the running VM. The other
items are open integration decisions. The order below is a discussion queue
within the [accepted implementation plan](generational-copying-gc-implementation-plan.md).
No production stage advances by completing an isolated test.

- [ ] [1. Protect weak cache guards during RC reclamation](#1-protect-weak-cache-guards-during-rc-reclamation)
- [ ] [2. Identify dead allocated slots](#2-identify-dead-allocated-slots)
- [ ] [3. Distinguish stable, immortal and moving storage](#3-distinguish-stable-immortal-and-moving-storage)
- [ ] [4. Handle stable slabs acquired during evacuation](#4-handle-stable-slabs-acquired-during-evacuation)
- [ ] [5. Cover weak stores during minor collection](#5-cover-weak-stores-during-minor-collection)
- [ ] [6. Retire remembered owners during full collection](#6-retire-remembered-owners-during-full-collection)
- [ ] [7. Account for ownership effects of weak repair](#7-account-for-ownership-effects-of-weak-repair)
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

## 1. Protect weak cache guards during RC reclamation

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

**Decision.** How should the RC runtime keep a guard safe to read or detach
it before reclamation? Audit other cache families and the weak shape
predecessor for the same lifetime assumption. Only the module-global case
has been reproduced.

**Close when** a permanent regression verifies that the guard is cleared or
still allocated before any subsequent read, then forces storage reuse and
checks that the next lookup observes the current binding.

## 2. Identify dead allocated slots

The [slab API](../src/memory/slab_allocator.h#L181) can produce an all-free
bitmap and install a completed one. The collector cannot yet enumerate the
occupied slots that will become free. It needs their addresses for teardown.

Both bitmaps use one for free. For each valid bitmap word after strong closure,

```cpp
dead = valid_slots & ~installed_free & scratch_free;
```

The installed bitmap includes reservations made during evacuation. Marking
clears survivor bits in scratch. Previously free slots and padding must never
be interpreted as object headers.

**Decision.** Consider a read-only dead-slot visitor on the slab. Keep stride,
offset and masking there. The caller must account for any uninitialized
reservations before treating returned addresses as constructed objects.

**Close when** a mixed slab yields each dead object once, skipping holes,
padding, old survivors and new copies. Include a partial last word and a
dedicated oversized slab. Enumeration must leave allocation state untouched.

## 3. Distinguish stable, immortal and moving storage

The [full test adapter](../tests/test_gc_real_layout_evacuation.cpp#L141)
selects every NonMoving object. [Immortal construction](../src/runtime/virtual_machine.h#L414)
also sets NonMoving. Mobility alone cannot select a sweep bitmap.

**Decision.** Define collection membership independently of mobility. Keep
[EvacuationSpaces](../src/gc/evacuation_spaces.h) responsible for selected
moving sources until the stable lookup design is settled. Immortal owners
need outgoing reference repair even though their storage survives.

**Close when** a full collection preserves a weak reference to an immortal,
clears one to an unreachable stable object, and repairs an immortal owner's
strong edge to a moving survivor. A minor collection must preserve an
uncollected stable target.

## 4. Handle stable slabs acquired during evacuation

An initial slab snapshot misses later mappings. Today's sweep asks for a
bitmap for **every current slab**, including oversized allocations. A missing
entry cannot safely mean all-free.

**Decision.** Either register new slabs with scratch storage as they arrive,
or explicitly exclude them from publication and preserve installed occupancy.
Both policies must enqueue and scan every fresh copy exactly once. Growth
must preserve outstanding scratch references. Copies placed into existing
slabs always need both allocation and survivor bits updated.

**Close when** one collection fills an existing hole, grows into another slab
and allocates an oversized survivor. Verify outgoing edges, weak aliases and
occupancy after sweep, then collect again with some roots removed.

## 5. Cover weak stores during minor collection

The [accepted young protocol](../proofs/gc/young-weak.md) records an old
owner on either a strong or weak store to a young target. A weak-only store
must trigger inspection without keeping the target alive. The runtime store
paths are still unwired.

**Decision.** Inventory cache population, replacement, construction and shape
backlinks. Reconcile the [weak-unit notes](gc-weak-repair-units.md) with the
single remembered-owner set and the mark-based stable resolver.

**Close when** an exhaustive scan agrees with remembered coverage. Exercise
weak-only dead targets, targets promoted through another root, overwritten
entries and repeated minors with real cache and shape layouts.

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

## 7. Account for ownership effects of weak repair

[Cache reset](../src/bytecode/code_object.cpp#L282) can release an expanded-call
plan's strongly owned keyword names. Their earlier marks may conservatively
keep them alive for this cycle. An RC decrement can also enqueue a raw pointer
in the zero-count table. The [weak proof](../proofs/gc/weak-repair.md#L77)
does not model those effects.

**Decision.** Specify reset behavior under each lifetime authority. Keep
deferred units addressable through late repair. Resetting one entry must
preserve adjacent queued entries and exclude reentrant reclamation.

**Close when** a real cache with a dead guard releases its plan exactly once,
an adjacent deferred entry still resolves, and no stale zero-count entry
survives storage retirement.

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
