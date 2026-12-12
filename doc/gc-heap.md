# GC Heap Design

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Partial |
| Scope | Slab ownership, allocation, and storage reuse in the moving and stable heaps |
| Owning layers | The heap owns mappings and allocation. The collector owns liveness, reference repair, and retirement. |
| Validated against | Existing allocator, isolated heap storage, and pointer tags at `6e190c47` (2026-12-05) |
| Supersedes | N/A |

The [generational GC design](generational-copying-gc.md#heap-spaces-and-movement-policy)
uses moving storage for ordinary allocations and a stable heap for objects that
must keep their addresses. The moving heap reuses storage in whole slabs after
evacuation. The stable heap can reuse individual slots while neighboring
objects stay in place. Most allocation pressure stays on the moving heap.

## Shared slab allocator

Separate mapping ownership from preparation for allocation. The constructor
maps the requested extent. The slab pool owns mappings and caches empty
slabs for reuse. The allocator that takes a slab from the pool
calls `initialize` before installing it as its current slab or allocating from
it.

`ThreadLocalHeap` uses `value_refcounted_ptr_tag` for ordinary and dedicated slabs.
The VM owns a shared, lazily created `BumpHeap` for immortal allocations.
The constructor takes the allocation offset used to prepare each slab.
Its mutex covers slab acquisition and byte reservation. Object construction
runs after releasing the mutex. The ordinary and immortal allocators share
one VM slab pool.

Each mapping starts on a 64 KiB boundary. Its first word holds a pointer
to the owning `SlabAllocator` for the lifetime of the mapping, including
cache reuse. Given an object start in a live slab, `SlabAllocator::from_object`
masks off the low address bits and reads that pointer. A dedicated oversized
mapping has only one object at the initial offset. Interior pointers and
addresses of released mappings cannot use this lookup.

Ordinary thread-local allocators initialize slabs in `TrackedBump` mode.
Reclamation uses the backpointer to clear each retired object's valid bit.
At batch release, the thread-local heap deinitializes empty, unpinned slabs
before returning them to the pool. `BumpHeap` records all slabs it acquires
and returns them on explicit release or destruction after retiring its
objects. Move operations transfer the slab list, allocation state and pool
association together. The VM's immortal allocator holds its slabs until
shutdown.

A newly mapped slab starts `Uninitialized`. The pool hands out and takes back
slabs in that state. Allocation and reclamation methods require an initialized
role. Pool destruction unmaps all remaining slabs.

```cpp
explicit SlabAllocator(size_t mapping_size);
void initialize(SlabMode mode, size_t offset, size_t stride = 0);
```

Initialization derives the first slot from the mapping base and tag offset,
computes the usable bounds, and prepares the metadata for the selected role.
Stable slabs require a positive stride that preserves the pointer tag. Both
bump roles require a zero stride. Initialization requires an uninitialized slab
and selects the allocation role. The current implementation supports
`Uninitialized`, `TrackedBump`, `Bump`, and raw `Stable` slots.

| Role | Allocation and reclamation |
|---|---|
| `TrackedBump` | Preserve today's bump allocator and valid-object-start bitmap for deferred reference counting. |
| `Bump` | Advance the cursor without touching the bitmap. Immortal storage holds whole slabs until shutdown. Moving storage can reuse them after evacuation. |
| `Stable` | Allocate fixed-stride slots and recycle individual slots through an inline free-slot bitmap. |

Allocation and reclamation entry points use role prefixes such as
`tracked_bump_`, `bump_`, and `stable_`. A private enum records
`Uninitialized` or the selected role in every build. The slow pool counter
sums valid objects in tracked bump slabs. Each allocation entry point asserts
its mode in Debug. The caller selects the entry point, and the Release
allocation path has no mode dispatch.
Each role uses its own release condition because the bitmaps have different
meanings and an evacuated moving slab can be retired as a whole.

## Moving heap

Use slab-backed bump allocation with variable-sized objects packed into the
current slab. The moving heap has no size classes. Follow the current
thread-local heap's inline allocation and out-of-line refill structure. Round
each full allocation extent once to the pointer-tag alignment. The inline
moving entry point checks whether the aligned extent fits and advances the
cursor. On exhaustion, the refill path acquires a slab large enough and
completes the reservation. `BumpHeap` remains storage for the isolated
copying collector. [Thread-local allocation](../src/memory/thread_local_heap.h) · [Isolated heap storage](../src/memory/bump_heap.cpp)

Worklist evacuation discovers objects through roots and references. The moving
allocation path can therefore omit per-object occupancy updates. Once evacuation
has copied the survivors and completed strong and weak reference repair, the
heap recycles the evacuated source slabs whole. Individual slots in those slabs
have no separate release step. [Copying design](generational-copying-gc.md)

## Stable heap

Start with eager sweeping and simple size classes. A collection can retire an
object and make its slot available while live neighbors remain in the slab.

### Slabs and thread ownership

- The stable heap globally owns and tracks every slab. The sweep can enumerate
  occupied slots in every slab, including slabs that are inactive for allocation.
- Each ordinary slab serves one size class. A thread acquires a current slab
  lazily for each class it uses. If that slab is exhausted, the thread first
  looks for a free slot in its own older slabs of the same class. The shared heap
  supplies another slab when the thread has no available slots for that class.
  The normal slot allocation path uses thread-local state.
- Sweep makes reclaimed slots available to the thread that allocates from the
  slab. The slab pool can reuse or unmap the whole slab once it is empty
  and no allocation cursor or other pin still holds it.
- Oversized objects get a dedicated mapping with one slot. The stable heap
  includes these slabs in its visitor and returns the whole slab to the pool
  after the object is retired.

This follows the ownership split of the existing allocator. `SlabPool` owns
mappings, and `ThreadLocalHeap` holds the current bump slab. The existing
allocator already has a dedicated large-object path and an empty-slab cache.
Stable slabs add reuse within a partially occupied slab. [Slab pool](../src/memory/slab_pool.cpp) · [Thread-local heap](../src/memory/thread_local_heap.cpp)

### Slot layout and reuse

Classify by the full allocation extent, including the header and trailing
storage. Pick the smallest supported stride that fits. Every stride is a
multiple of 32 bytes so all slots preserve the low pointer tag bits. Under the
current encoding, ordinary managed object addresses are 16 modulo 32, and
interned addresses are 8 modulo 32. Collectible stable objects use the ordinary
managed tag. A 48-byte request therefore needs a stride of at least 64 bytes.
[Pointer tags](../src/object_model/value_tags.h)

Each stable slab has one free bit per slot in an inline bitmap. The index for
an object start is `(address - first_slot) / stride`. The address must be within
the slot area and the offset must be divisible by the stride. `first_slot`
includes the tag offset. The slab's stride supplies the physical slot extent
even if an object's logical size changes.

A set bit means the slot is available for allocation. The collector can
enumerate allocated slots by inverting the free bits within the valid slot
range.

Each slab reserves a second inline bitmap for stable collection.
[StableSpaces](../src/gc/stable_spaces.h) sets the participation flag on
existing slabs in the selected heaps and initializes their scratch bits
to free for every valid slot. Slabs acquired during collection start with
participation disabled, including slabs recycled from the pool. Ending
participation leaves the scratch storage untouched until the next collection.

On a participating slab, `stable_try_mark` clears the scratch free bit and
returns true on the first visit. The installed bitmap continues to govern
allocation. After weak repair, `StableSpaces::sweep` visits dead slots across
all selected heaps before any heap publishes its completed bitmaps. The
caller supplies retirement logic. The [native teardown fixture](../tests/test_gc_real_layout_evacuation.cpp#L705)
exercises real destructors before reuse. In the first production tracing
mode every collectible stable heap participates in each full collection.
Generational owner tracking is deferred to the nursery rollout.

Stable initialization derives the active bitmap word count from the number of
slots. Padding bits in the last active word stay zero. Each slab keeps a word
cursor and reads the current free mask directly from the bitmap. Allocation
uses the lowest set bit and clears it. When a word is exhausted, the slow path
checks the active word bound before loading another word. Releasing a slot
sets its bit and rewinds the cursor if the slot is in an earlier word. A sweep
updates the bitmap in bulk. Both keep free-slot bookkeeping in slab metadata.

### First milestone and open choices

`StableSizeClass` owns the allocation state and slab inventory for one
stride. During publication the size class rebuilds its list of slabs with
room and returns empty participating slabs to the pool. A fresh current slab
keeps its cursor. Earlier fresh slabs filled before allocation moved on.
A final sweep retires all slots before destruction.

Keep one object alive in a stable slab, reclaim its neighbors, and allocate new
objects of the same class into the freed slots without acquiring another slab.
The survivor keeps its address. When the last object and allocation hold are
gone, the slab pool can recycle the whole slab.

`StableHeap` groups power-of-two strides from 32 bytes through 16 KiB and routes
larger requests to their own slab. Oversized strides preserve the managed tag.
Their logical mapping extents are rounded to the slab lookup granule, and the
mapping can fit only one slot. Tests exercise this heap with the default slab
pool.

Tune the initial class sizes and large-object cutoff using the stable
allocation mix. Decide what happens to partly occupied slabs
when their allocating thread exits. Native re-entry and handle design remain
separate from the allocator design.

[Boehm GC](https://github.com/bdwgc/bdwgc/blob/master/docs/gcdescr.md#allocation)
uses size-segregated free lists. [Go's allocator](https://go.dev/src/runtime/mbitmap.go)
and [jemalloc](https://jemalloc.net/jemalloc.3.html) show how a bitmap can track
fixed-size reusable slots.

## First refactor

Separate mapping construction from initialization and convert existing callers
to the role-specific entry points. Preserve deferred reference counting and
the current reclamation behavior while establishing the new slab boundary.
The first refactor leaves production moving allocation, stable allocation, and
tracing reclamation for their own slices.
