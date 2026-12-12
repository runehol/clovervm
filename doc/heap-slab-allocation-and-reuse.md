# Heap Slab Allocation and Reuse

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Heap slab allocation, accounting, reclamation, release, and reuse |
| Owning layers | Allocator, heap metadata, deferred reclamation, and safepoints |
| Validated against | `6120300` (2026-05-15) |
| Supersedes | N/A |

The API names and lookup table below describe the revision listed above.
The current implementation uses `SlabPool` and a per-mapping backpointer.
See the [GC heap design](gc-heap.md#shared-slab-allocator) for current
ownership and lookup rules.

## Overview

This document describes the heap slab allocation and reuse part of CloverVM's
memory substrate. The design combines:

- Thread-local bump allocation
- Heap reference counting (RC), with atomic operations reserved for the
  multi-threaded/no-GIL version
- Deferred reclamation via safepoints
- Whole-slab release, with reuse as the next pooling step

The system is explicitly non-moving to preserve object address stability, which is required for compatibility with C extensions and direct pointer usage.

The design is structured so that:

- object liveness is determined by RC + ZCT + safepoint validation
- memory is released initially at slab granularity
- allocation remains fast by routing requests to thread-local active slabs

The first implementation uses one ordinary slab family for regular allocations.
Size-class slabs are a later extension; they improve placement but do not change
the lifetime or reclamation model.

---

## Allocation Architecture

### Thread-Local Allocation

Each thread owns a `ThreadLocalHeap` containing its current ordinary slab
allocator:

- Allocation is performed via bump pointer within the current slab.
- This path is lock-free and extremely fast.
- When the slab is exhausted, the slow path opens a fresh slab, transfers the
  active allocator pin, gives the old slab to the current reclamation epoch, and
  allocates from the new slab. Ordinary free-slab reuse is not part of the
  current plan.
- `switch_to_new_slabs()` explicitly opens fresh active slabs. VM startup uses
  this after builtin initialization so long-lived bootstrap allocations do not
  share ordinary slabs with later runtime allocations.

This preserves the fast-path property of the original design. Later size-class
routing can improve packing and reduce fragmentation caused by mixing very
different object sizes in the same slab.

### Global Heap

The `GlobalHeap` is responsible for:

- Allocating new slabs (via OS-backed allocation)
- Allocating large objects (see below)
- Maintaining the slab lookup table
- Eventually maintaining pools of free slabs for reuse
- Serving slab refill requests from thread-local heaps

It is not involved in per-object allocation on the fast path.

---

## Size Classes

Size-class slabs are not part of the first implementation pass. The baseline
allocator has one ordinary slab family for regular allocations. The size-class
design below is a later extension that should not obscure the core reclamation
invariants.

### Classification

Small and medium-sized allocations are routed into size classes.

A simple implementation may classify requests by the highest set bit of the allocation size, for example:

```c
class_id = floor_log2(allocation_size);
```

or equivalently using a count-leading-zeros based implementation.

Classification must be performed using the final aligned allocation size, not the raw requested payload size. This includes:

- object header size
- alignment padding
- dynamic payload bytes from type-local `allocation_size_for(...)` helpers

### Purpose

Size classes are used to improve object placement, not to change object liveness semantics.

The goal is to cluster similarly sized objects into the same slab family so that:

- allocation remains simple
- slabs have more uniform contents
- whole-slab reuse becomes more effective
- future partial-slab reuse remains possible if needed

### Slab Sizing

Each size class may use a slab size chosen so that the expected number of objects per slab remains within a reasonable target range.

The intent is not to enforce exactly equal object counts across all classes, but to avoid extremes such as:

- very small classes producing excessively large slabs
- medium-sized classes producing slabs with too few objects to make whole-slab reuse effective

Slab sizes should therefore be:

- page-aligned
- quantized to a small set of practical sizes
- bounded by minimum and maximum slab sizes

Very large objects remain outside the size-class slab system and use dedicated slabs.

### Future Implementation Checklist

When size classes are introduced:

1. Compute the final aligned allocation size before classifying.
2. Define a small initial set of size classes.
3. Replace the single ordinary active slab with active slabs by size class in
   `ThreadLocalHeap`.
4. Route small and medium allocations to the active slab for their size class.
5. On exhaustion, open a fresh slab for that size class and remember it in
   `epoch_slabs_since_reclamation`.
6. Keep dedicated large-object slabs outside ordinary size classes.
7. Reset active-since-reclamation lists after reclamation to all currently
   active size-class slabs.
8. Preserve the post-bootstrap `switch_to_new_slabs()` behavior across all
   active size classes.

Validation should prove that classification uses final aligned allocation size,
each size class has independent active slab switching, slab switches update the
active-since-reclamation list, bitmap young-object discovery scans all active
size-class slabs after post-reclamation reset, and allocation/interpreter tests
continue to pass.

---

## Large Object Allocation

Objects exceeding a size threshold are allocated separately:

- A dedicated slab is created sized specifically for the object.
- The slab contains exactly one object.
- This slab is logically owned by the allocating thread.

Dedicated large-object slabs use the same valid-object bitmap API as ordinary
slabs, with no active allocator pin because the dedicated slab is never
installed as an active allocation slab. The allocating thread records the slab in
its current reclamation epoch and holds an epoch discovery pin until reclamation
scans that slab. Successful construction marks bit 0 in the bitmap; failed
construction leaves the slab with no valid object bit and the normal epoch finish
drops the discovery pin and asks `GlobalHeap` whether the slab is empty.

The dedicated-slab threshold is a policy decision. It should prevent oversized
objects from being mixed into ordinary slabs, and later size-class routing should
keep the threshold consistent with its slab sizing strategy.

---

## Object Lifetime Model

### Reference Counting

- Heap references use `INCREF` / `DECREF` helper operations. The current
  single-threaded implementation uses plain refcount fields behind those
  helpers; the multi-threaded/no-GIL version should make the operations atomic.
- When `DECREF` reduces the reference count to zero, the object is not immediately reclaimed.

### Zero Count Table (ZCT)

- Objects whose reference count reaches zero are placed in a per-thread Zero Count Table.
- These objects are considered candidates for reclamation, not immediately dead.

### Safepoint Validation

Reclamation occurs only after safepoint arrival:

1. All threads reach a safepoint.
2. Stack and register roots are scanned.
3. Objects in the ZCT that are still reachable remain in the ZCT.
4. Remaining objects are considered truly dead and are reclaimed.

This ensures correctness in the presence of:

- deferred stack/register references
- concurrent execution without a global interpreter lock

---

## Slab Reclamation Strategy

### Slab Metadata

Each slab maintains:

- `valid_object_bitmap`: valid constructed object header slots
- `n_slab_pins`: active allocator and epoch discovery lifetime pins
- slab family or slab kind metadata
- allocation bounds / bump pointer state

The bitmap records object presence; pins record temporary slab lifetime
ownership. `SlabAllocator` does not remember its owning `GlobalHeap`, and pin
drops never release or unmap a slab as a side effect. `GlobalHeap` owns lookup
removal and unmapping through explicit `release_slab_if_empty()` calls.

A slab is releasable only when both conditions hold:

- its valid-object bitmap is empty;
- `n_slab_pins == 0`.

This means a slab with no constructed objects is still not reusable if it
remains installed as an active allocation slab.

### Object Allocation And Construction

Object allocation proceeds in three steps:

1. Reserve raw memory via bump allocation from the selected slab.
2. Run the object constructor.
3. If construction succeeds, mark the object in the slab's valid-object bitmap
   and make it visible to the system. If construction fails, leave the reserved
   bump memory as an unmarked hole.

Only successfully constructed objects participate in reference counting and
reclamation.

Each constructed object also has a heap lifecycle state. The ZCT lifecycle
prevents duplicate zero-count entries and protects against double reclamation.
See [Refcounting and Reclamation](refcounting-and-reclamation.md) for the
`Normal`, `InZct`, `Reclaiming`, and `Dead` state machine.

### Reclamation

At safepoint:

- each truly dead object is:
  - torn down through native-layout descriptors, clearing owned cells before
    releasing copied child values
  - accounted for by clearing its valid-object bit and remembering the slab for
    a later release check

Teardown may release child objects. If those children reach zero, they are added
to the active ZCT and may be processed during the same safepoint.

### Valid-Object Bitmap

Each slab maintains a valid-object bitmap as the authoritative set of
constructed heap object headers in that slab. One bit represents one possible
object header slot. For the ordinary 64 KiB slab and 32-byte heap pointer
granularity:

```text
65536 bytes / 32 bytes = 2048 bits = 256 bytes = 32 uint64_t words
```

Failed construction never sets the bit, so abandoned bump memory is naturally
skipped by slab walks. Dedicated large-object slabs use the same bitmap API:
they have one valid object header slot, so bit 0 is the only meaningful bit.
The bitmap does not scale with dedicated slab byte size.

The bitmap replaces per-object slab reclaim blockers. It does not replace slab
lifetime pins.

### Bitmap Indexing

Bitmap indexing is allocation-lattice-relative:

```cpp
bit_index = (object_header - slab->first_object_header) >> 5;
```

Debug checks should enforce:

```cpp
object_header >= slab->first_object_header
(object_header - slab->first_object_header) % 32 == 0
bit_index < ValidObjectBitmapBits
```

For ordinary refcounted slabs, `first_object_header` is the first possible
object header address for that heap's pointer tag offset. For dedicated slabs,
`first_object_header` is the dedicated object's header address, and the
dedicated allocation path should only ever set bit 0.

### Slab Pins

Use one underlying slab pin count, with named methods for the ownership role at
the call site:

```cpp
slab->add_active_allocator_pin();
slab->drop_active_allocator_pin();

slab->add_epoch_discovery_pin();
slab->drop_epoch_discovery_pin();
```

The two method categories update the same `n_slab_pins` counter. They exist so
call sites say why the slab is being kept alive:

- an active allocator pin is held while a `ThreadLocalHeap` may allocate from
  that slab;
- an epoch discovery pin is held while a thread-local reclamation epoch list
  needs to scan that slab's valid-object bitmap.

Pin drops never release or unmap a slab as a side effect. `SlabAllocator` owns
local pin accounting; `GlobalHeap` owns registration, slab lookup removal, and
unmapping. Callers are responsible for checking releasability at explicit batch
points after they are done touching the slab:

```cpp
slab->drop_epoch_discovery_pin();
global_heap.release_slab_if_empty(slab);
```

### Active-Slab Epoch Lists

`ThreadLocalHeap` owns the list of slabs to scan for young zero-refcount
objects:

```cpp
std::vector<SlabAllocator *> epoch_slabs_since_reclamation;
uint32_t ordinary_inactive_slabs_since_reclamation = 0;
size_t dedicated_large_bytes_since_reclamation = 0;
```

This is thread-local allocator epoch state, not VM-global state. Presence in an
epoch list is distinct from being installed as an active allocation slab. Each
role owns its own pin. A slab can be active only, epoch-listed only, both, or
neither. In practice, newly installed ordinary active slabs should also be
remembered for the current epoch so allocations made from them can be discovered
later.

The epoch slab list is updated when the thread-local heap installs an active
ordinary slab:

```cpp
remember_epoch_slab(new_slab);
```

Each call appends exactly one epoch-list membership and adds exactly one epoch
discovery pin. It happens on construction, `switch_to_new_slabs()`, ordinary
slab exhaustion, and future size-class active slab switches. These paths are
responsible for not adding the same slab twice in one epoch. Remembering does
not happen on every allocation.

When an ordinary active slab is switched out, increment
`ordinary_inactive_slabs_since_reclamation`. This counter is seeded to zero
after reclamation and is the first ordinary-slab policy trigger: it counts how
many ordinary allocation slabs have gone inactive during the current epoch.
Switching out also drops the old slab's active allocator pin. The caller then
does not need to run a release check: ordinary active slabs are already
epoch-listed, and that epoch discovery pin keeps the slab alive until
reclamation scans the list and performs batched release checks.

Dedicated large-object slabs do not count as ordinary inactive slabs. They
claim a slab on their own, are never installed as ordinary active allocation
slabs, and would distort the ordinary slab switch policy. Track them through
the shared epoch slab list and the dedicated byte counter. The epoch entry owns
the epoch discovery pin whether construction later succeeds or fails; failed
construction leaves no valid-object bit, so the normal epoch finish can drop
the discovery pin and ask `GlobalHeap` whether the slab is empty.

After each reclamation, reset the list to the slabs that are active right now:

```cpp
drop epoch discovery pins for scanned epoch slabs
release empty scanned epoch slabs
epoch_slabs_since_reclamation = current_active_slabs();
add epoch discovery pins for those current active slabs
ordinary_inactive_slabs_since_reclamation = 0;
dedicated_large_bytes_since_reclamation = 0;
```

This is required because an active slab may receive more allocations before the
next slab switch. Today there is one ordinary active slab. With size classes,
`current_active_slabs()` becomes one active slab per size class.

One epoch-list membership owns one epoch discovery pin. The allocation/switch
paths should make duplicate membership impossible by design; debug assertions
can check that invariant.

### Young-Object Discovery

Reclamation has two candidate sources:

- **ZCT entries**: older zero-refcount objects and objects that reached zero
  through heap `DECREF`.
- **Epoch slabs**: ordinary and dedicated young objects that may never have
  entered the ZCT because their only references were managed stack values.

VM-global reclamation iterates registered `ThreadState`s. For each thread, it
processes that thread's ZCT and scans the valid-object bitmap for the slabs in
that thread's `ThreadLocalHeap::epoch_slabs_since_reclamation`.

For each bitmap-discovered young object:

```text
if refcount > 0:
    ignore
if lifecycle_state != Normal:
    ignore; the ZCT/lifecycle path already owns it
if root_set contains object identity:
    Normal -> InZct
    append to a ZCT
else:
    Normal -> Reclaiming
    reclaim through the normal teardown path
```

If a young zero-refcount object is stack-rooted, it must be moved into a ZCT.
When that stack root disappears later, no heap `DECREF` may occur to rediscover
the object.

ZCT processing and young-slab discovery are candidate producers for one
reclamation mechanism. They share lifecycle transitions, root filtering, native
descriptor teardown, and slab release batching.

### Slab Release Checks

Object reclamation does not release slabs eagerly. It clears valid-object bits
and batches slab release checks until reclamation teardown is complete.

After all candidate processing is complete:

```cpp
for(SlabAllocator *slab: scanned_epoch_slabs)
    slab->drop_epoch_discovery_pin();

for(SlabAllocator *slab: touched_slabs)
    global_heap.release_slab_if_empty(slab);
```

The release-check set includes slabs whose valid-object bits were cleared and
epoch slabs whose discovery pins were dropped. Reclamation must not unmap slabs
while candidate sources are still being scanned.

Object extent is descriptor-driven through
`object_size_in_bytes(const HeapObject *)`, but bitmap discovery does not need
to query object extent. The bitmap enumerates candidate object starts directly.

### Reclamation Request Policy

Reclamation request policy can be refined after the mechanism is stable. Useful
triggers include:

- ZCT length
- ordinary inactive slab count since the previous reclamation
- dedicated large-object bytes since the previous reclamation
- total committed slab bytes

Every-safepoint reclamation remains a testing mode, not a production policy.

Policy tests should prove that each trigger requests safepoint reclamation
without reclaiming at arbitrary program points, multiple pending requests
coalesce into one safepoint, repeated allocate/drop/safepoint cycles remain
stable under the policy triggers, and debug counters stay internally consistent.

### Whole-Slab Release And Later Reuse

- callers run `GlobalHeap::release_slab_if_empty()` at explicit batch points
  after they are done touching candidate slabs
- `GlobalHeap` unregisters empty, unpinned slabs from the lookup map and
  deallocates them with `munmap`
- a later policy may retain fully reclaimed slabs on a free list instead of
  immediately unmapping them

At this stage, ordinary slabs are not reused; they are released when fully
unblocked. The reuse design remains whole-slab granularity when the free-slab
pool is added.

### Slab Lookup

Reclamation needs to find the owning slab for a dead `HeapObject *` so it can
clear the object's valid bit and eventually release the slab if it becomes
empty and unpinned. The object header should not carry a per-object slab
pointer. Instead, slab ownership is allocator metadata.

The global heap maintains a lookup table from heap lookup granules to slab
metadata:

```c++
std::unordered_map<uintptr_t, Slab *> slab_lookup;
```

The slab lookup granule is fixed at 4 KiB in the first design. Slab mappings are
required to start on a lookup-granule boundary. Logical slab sizes do not need to
be lookup-granule multiples; lookup registration covers every granule touched by
the slab's half-open address range. The lookup key is the address shifted by the
granule shift:

```c++
static constexpr uintptr_t SlabLookupGranuleShift = 12;
static constexpr size_t SlabLookupGranuleSize =
    size_t(1) << SlabLookupGranuleShift;

uintptr_t slab_lookup_key_for_address(void *ptr) {
    return reinterpret_cast<uintptr_t>(ptr) >> SlabLookupGranuleShift;
}
```

On slab creation, every lookup granule covered by the slab is registered to that
slab:

```c++
for(uintptr_t key = slab_lookup_key_for_address(slab->start);
    key <= slab_lookup_key_for_address(slab->end - 1);
    ++key) {
    slab_lookup.emplace(key, slab);
}
```

Lookup during reclamation is then:

```c++
Slab *slab_for_address_unlocked(void *ptr) {
    auto it = slab_lookup.find(slab_lookup_key_for_address(ptr));
    assert(it != slab_lookup.end());
    return it->second;
}
```

The hard invariant is that every reclaimable heap object address maps to exactly
one slab metadata record by slab lookup key. No two slabs may share one lookup
granule. The map is owned by `GlobalHeap`. Registration happens under the heap
lock when a slab is created. Hot lookup uses `slab_for_address_unlocked`;
callers must ensure the map is stable, such as during safepoint reclamation or
while already holding the heap lock. Dedicated large-object slabs use the same
registration mechanism as ordinary slabs.

---

## Allocation Fast Path

For ordinary objects in the first implementation, allocation proceeds as
follows:

1. Compute final aligned allocation size.
2. Attempt bump allocation from the thread’s current ordinary slab.
3. If the fast path cannot satisfy the request, call the non-inlined slow path.
4. If the allocation exceeds the dedicated-slab threshold, bypass the ordinary
   slab path and allocate a dedicated slab.
5. Otherwise open a fresh ordinary slab, add the new active allocator pin, drop
   the old active allocator pin, remember the new slab in the current
   reclamation epoch, then reserve the object.

This preserves a simple fast path while avoiding general-purpose free-list allocation.

---

## Concurrency Model

### Reference Counts

- Object reference counts are plain fields in the first single-threaded design.
- Future multi-threading should make refcount transitions atomic, because
  references may be modified by multiple threads.

### Slab Pins

- `slab->n_slab_pins` is non-atomic in the first single-threaded design.
- Active allocator pins are added when a slab is opened for allocation and
  dropped when that slab is closed for allocation.
- Epoch discovery pins are added when a slab enters a thread-local reclamation
  epoch list and dropped after reclamation scans that epoch.
- Slabs are logically owned by a single thread for allocation purposes.

### Global Structures

- Future free slab pools are synchronized.
- The global heap is only accessed on slow paths.

---

## Failure and Exception Handling

To maintain correctness:

- reserving bump memory does not make an object visible to reclamation;
- successful construction marks the valid-object bit;
- failed construction leaves no valid-object bit to clear.
- The reserved bump memory is abandoned; whole-slab reclamation eventually
  recovers it.

This keeps the normal construction path simple: failed construction never marks
an object as valid, and successful construction has exactly one valid-object bit
to clear during reclamation.

---

## Properties

### Advantages

- Fast allocation path (bump pointer, thread-local)
- No object movement (stable addresses)
- Simple whole-slab release path now, with whole-slab reuse as a later policy
- Simple reclamation model
- Low synchronization overhead

### Limitations

- No partial slab reuse (fragmentation from mixed lifetimes remains possible)
- Cyclic garbage is not reclaimed
- Reclamation is delayed until safepoint completion
- Size-class routing is deferred, so early placement may mix object sizes within
  ordinary slabs
- Ordinary free-slab reuse is deferred; fully unblocked slabs are currently
  unregistered and unmapped

---

## Rationale for Size-Class Slabs

The size-class slab design addresses a different problem from hole tracking.

- Size-class slabs improve placement by clustering similarly sized objects together.
- Whole-slab reuse remains the primary reclamation mechanism.
- The design does not attempt to reuse holes inside partially live slabs.

This means the allocator remains simple and fast, while reducing fragmentation caused by mixing very different object sizes within the same slab family.

If future measurements show that slabs frequently become mostly dead but remain pinned by a small number of surviving objects, then a later design may add partial-slab reuse. That is a separate extension and is not required for the current scheme.

---

## Future Extensions

Possible future improvements include:

- Partial slab reuse within size classes
- Cycle detection and collection
- More sophisticated size-class subdivision
- Lifetime-based segregation in addition to size-based segregation
- More advanced slab reuse policies

---

## Summary

The system combines deferred reference counting with thread-local slab
allocation and whole-slab reclamation:

- allocation is fast and thread-local
- object liveness is determined by RC + ZCT + safepoint validation
- the first implementation uses one ordinary slab family for regular allocations
- large objects use dedicated slabs
- memory reuse occurs at slab granularity

This provides a simple, correct, and performant baseline without introducing
partial-slab reuse complexity. Size-class slabs can be added later to improve
object placement without changing the core reclamation model.
