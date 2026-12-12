# Heap Slab Allocation and Reuse

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Heap slab allocation, accounting, reclamation, release, and reuse |
| Owning layers | Allocator, heap metadata, deferred reclamation, and safepoints |
| Validated against | Relevant allocator and collector contracts at `1ee26bd2` (2026-12-12) |
| Supersedes | N/A |

The VM shares one [SlabPool](../src/memory/slab_pool.cpp) across allocators.
Each allocator borrows mappings, prepares them for one role and decides when
their contents can be discarded. The pool owns the mappings for their entire
lifetime. The [GC heap design](gc-heap.md) describes stable slot reuse and
evacuation. This contract covers their common storage and the running VM's
deferred reference counting.

## Allocation architecture

| Allocator | Slab role | Discovery and release |
|---|---|---|
| `ThreadLocalHeap` | `TrackedBump` | Epoch lists and valid object starts. Return the whole slab when empty and unpinned. |
| `BumpHeap` | `Bump` | The heap records all slabs. Its owner retires their contents before bulk release. |
| `StableHeap` | `Stable` | Size classes and dedicated slabs. Sweep can reclaim individual slots or return empty slabs. |

Production uses the first row for collectible objects and the second for
immortals. The isolated collector also uses `BumpHeap` for moving storage
and `StableHeap` for non-moving destinations.

### Mapping and reuse

[SlabAllocator](../src/memory/slab_allocator.cpp) owns one mapping. Its
constructor checks the pointer-distance limit before mapping. Ordinary slabs
are 64 KiB. Every mapping, including a dedicated one, starts on a 64 KiB
boundary. The logical length of a dedicated slab can differ from that alignment.

`acquire_slab` hands out an uninitialized slab. The borrower calls
`initialize(mode, offset, stride)` before allocation. A mode stays fixed
until deinitialization. The pool serializes acquisition and return. Ordinary
allocation within a current slab takes no pool lock.

Before `return_empty_slab`, end collection participation and deinitialize
the slab. The pool caches up to `DefaultAllocationBudget / DefaultSlabSize`
mappings of its configured slab size. With the defaults, 64 empty slabs
cover one 4 MiB allocation budget. The pool reuses the newest first and
evicts the oldest on overflow. It releases other
sizes immediately. A cached mapping can change roles on its next acquisition.
At shutdown the pool unmaps remaining slabs. It does not run object teardown.

### Slab lookup

[SlabAllocator::from_object](../src/memory/slab_allocator.h) rounds a known
live object start down to the mapping boundary and reads the slab pointer
stored in the first word. Both tag offsets leave room for this pointer. Every
object starts within the first 64 KiB because a larger mapping contains just
one object at the initial offset. The pointer survives pool reuse.

Never use this operation to validate an arbitrary address, an interior pointer
or a stale reference. The [evacuation index](../src/gc/evacuation_sources.cpp)
answers a different question. It indexes 4 KiB granules of selected moving
sources for one collection. RC reclamation maintains no address registry.

## Tracked bump allocation

[ThreadLocalHeap](../src/memory/thread_local_heap.h) initializes its current
slab with `value_refcounted_ptr_tag` (16 bytes). Reservations round up to
32 bytes. Small requests advance the cursor inline. On exhaustion the
[slow path](../src/memory/thread_local_heap.cpp) switches to a fresh ordinary
slab. Requests of at least 32 KiB get a dedicated slab sized for the offset
and rounded extent. The ordinary cursor stays in place.

### Valid-object bitmap

`allocate` returns the reservation and its slab. `make<T>` constructs the
object, sets NonMoving for a layout declaring `native_destroy`, then publishes
the object start. A reservation alone sets no valid bit. Bit positions count
32-byte steps from the first possible header. Larger objects set only their
start bit. A dedicated allocation uses bit zero regardless of its size.

This bitmap answers which constructed objects remain present. It cannot
tell whether a particular object is reachable. Stable slabs use the opposite
bit convention and index by slot stride.

### Slab pins

The active allocator holds one pin on its current slab. Each entry in an
allocation epoch holds a separate discovery pin, including entries for
dedicated slabs. Both use the same counter. Dropping a pin never unmaps
storage.

Switching slabs pins and records the new slab and drops the old active pin.
The old discovery pin survives until the epoch ends. When a parent adopts a
child heap's epoch, it takes the entries and pressure counters with their
existing discovery pins. At thread-local heap destruction the allocator
drops its active pin, drops outstanding discovery pins and checks those slabs
for release.

### Reclamation request policy

The slow path requests a safepoint when the inactive epoch slab count exceeds
eight or dedicated requested bytes exceed 64 KiB, provided a request flag is
installed. The allocator never runs collection inside the reservation.
See [safepoint requests](refcounting-and-reclamation.md#safepoint-requests).

### Young-object discovery

Here “young” means recently allocated under RC. These objects start with
generation `Old` in the header. The epoch list lets reclamation discover
objects that have never received a decrement, without enqueuing every
allocation. It cannot substitute for the complete stable slab inventory
required by full tracing.

### Slab release checks

[Reclamation](../src/memory/heap_reclamation.cpp) takes one root snapshot.
For each thread it then performs the following steps.

1. Process the zero-count table and scan epoch bitmaps. Either can trigger
   teardown. After child release and native destruction, recover the slab,
   set the lifecycle to `Dead`, clear the valid bit and remember the slab.
   Cascading releases can reach objects on slabs from much older epochs.
2. Finish the epoch, reset pressure counters and record the current slab for
   the next epoch. Drop each finished discovery pin and add that slab to
   the same deduplicated set of release candidates.
3. Call `ThreadLocalHeap::release_slab_if_empty` for each candidate.
   A valid object or any pin prevents release. Otherwise deinitialize the
   slab and return it to the pool.

A single survivor keeps an entire tracked slab resident. Tracked allocation
never reuses a hole. The [stable heap](gc-heap.md#stable-heap) can reuse
holes after weak repair and retirement.
