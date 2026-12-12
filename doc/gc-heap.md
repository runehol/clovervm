# GC Heap Design

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Partial |
| Scope | Slab ownership, allocation, and storage reuse in the moving and stable heaps |
| Owning layers | The heap owns mappings and allocation. The collector owns liveness, reference repair, and retirement. |
| Validated against | Relevant allocator and collector contracts at `1ee26bd2` (2026-12-12) |
| Supersedes | N/A |

The default RC build uses tracked bump allocation for collectible objects.
The [stage 8 tracing build](generational-copying-gc-implementation-plan.md#8-transfer-lifetime-authority-to-tracing)
uses `StableHeap` for all collectible objects. Both use `BumpHeap` for immortals.

[Full movement](generational-copying-gc.md#full-movement-before-generations)
adds separate moving bump heaps for admitted allocations. Every collection
evacuates all moving inputs into fresh destinations and sweeps the stable
heaps. Only [stage 10](generational-copying-gc.md#generational-policy)
divides moving storage into nursery and old roles.

## Shared slab allocator

Separate mapping ownership from preparation for allocation. The constructor
maps the requested extent. The slab pool owns mappings and caches empty
slabs for reuse. The allocator that takes a slab from the pool
calls `initialize` before installing it as its current slab or allocating from
it.

`ThreadLocalHeap` uses `value_refcounted_ptr_tag` for ordinary and dedicated slabs.
The VM owns a shared, lazily created `BumpHeap` for immortal allocations.
The constructor takes the allocation offset used to prepare each slab.
The VM serializes immortal slab acquisition and byte reservation.
Object construction runs after releasing the mutex. The ordinary and immortal allocators share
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
and returns them on explicit release or destruction. The caller must retire
the contents first. Move operations transfer the slab list, allocation state and pool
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

[BumpHeap](../src/memory/bump_heap.cpp) acquires its first ordinary slab
on construction. Small reservations advance the cursor inline. If a request
does not fit, the slow path switches to another ordinary slab. Requests of
at least 32 KiB use a dedicated mapping and preserve the current cursor.
The heap returns a byte pointer and records every slab for `visit_slabs`
and `release_slabs`.

The isolated collector selects moving inputs by building a collection-local
[page index](../src/gc/evacuation_sources.cpp) from the chosen bump heaps.
The caller supplies each source generation. Destination heaps stay outside
the index, even when they contain objects of the same generation.

Worklist evacuation discovers objects through roots and references. The moving
allocation path can therefore omit per-object occupancy updates. Once evacuation
has copied the survivors and completed strong and weak reference repair, the
heap recycles the evacuated source slabs whole. Individual slots in those slabs
have no separate release step. [Copying design](generational-copying-gc.md)

## Stable heap

[StableHeap](../src/memory/stable_heap.h) borrows the shared pool. Its caller
serializes access and completes a final sweep before destruction. The VM
still needs to define ownership of heaps that outlive an allocating thread.

### Slabs and thread ownership

Each [StableSizeClass](../src/memory/stable_size_class.cpp) has one stride
and acquires slabs lazily. `slabs` lists every slab it holds, including full
slabs. `current_slab` serves the fast path. After sweep, `available_slabs`
contains partially occupied slabs available for refill. Refill takes one
from that list before asking the pool. The class removes it from the list
when making it current.

`StableHeap` selects the smallest power-of-two stride that fits, from 32
bytes through 16 KiB. Larger allocations get a dedicated one-slot slab with
a 32-byte rounded stride. The logical mapping length includes the tag offset
and rounds up to 4 KiB. The heap visitor includes these slabs as well as
every size class.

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
allocation. A copy into an existing hole consumes both bits, first at
allocation and then at marking. On a newly acquired slab only the installed
bitmap changes. The collector queues each fresh copy once when it installs
forwarding on the source.

After strong closure and weak repair, `StableSpaces::sweep` visits dead slots
in every participating heap before publishing any bitmap. A dead slot has
a clear installed bit and a set scratch bit. The caller supplies retirement
logic. The [native teardown fixture](../tests/test_gc_real_layout_evacuation.cpp#L627)
exercises real destructors before reuse. Abandoning selection without a sweep
clears participation without publishing the scratch bitmap.

Stable initialization derives the active bitmap word count from the number of
slots. Padding bits in the last active word stay zero. Each slab keeps a word
cursor and reads the current free mask directly from the bitmap. Allocation
uses the lowest set bit and clears it. When a word is exhausted, the slow path
checks the active word bound before loading another word. Releasing a slot
sets its bit and rewinds the cursor if the slot is in an earlier word. A sweep
updates the bitmap in bulk. Both keep free-slot bookkeeping in slab metadata.

### Sweep publication

`stable_apply_sweep` copies active scratch words into the installed bitmap,
counts free bits in the same pass, resets the cursor and ends participation.
Full slabs stay in the inventory. Partial slabs rejoin the refill list.
Empty slabs return to the pool. A newly acquired current slab keeps its
cursor and participates in the next collection. The
[multi-slab test](../tests/test_gc_real_layout_evacuation.cpp#L445)
covers both a reused hole and new mappings across successive collections.

Class sizing and the oversized cutoff can be tuned after measuring the
production allocation mix.

[Boehm GC](https://github.com/bdwgc/bdwgc/blob/master/docs/gcdescr.md#allocation)
uses size-segregated free lists. [Go's allocator](https://go.dev/src/runtime/mbitmap.go)
and [jemalloc](https://jemalloc.net/jemalloc.3.html) show how a bitmap can track
fixed-size reusable slots.
