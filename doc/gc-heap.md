# GC Heap Design

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Minor collections promote into the old heap. Full collections replace it and sweep stable storage. |
| Scope | Slab ownership, allocation, and storage reuse in the moving and stable heaps |
| Owning layers | The heap owns mappings and allocation. The collector owns liveness, reference repair, and retirement. |
| Validated against | Collection and allocation policy at `b47c67f1` |
| Supersedes | N/A |

The prototype uses two young bump spaces per thread and two shared old
bump heaps per VM. One of each pair holds exact builtin floats at offset 24.
The other holds ordinary movable objects, including float subclasses, at
offset 16. See
[D-0023](decision-log.md#d-0023-use-binary64-bits-for-exact-float-identity).
Collectible layouts that require a
fixed address use `StableHeap`. Immortals use a separate bump heap. The
[collection policy](generational-copying-gc.md#heap-ownership-and-allocation)
specifies which heaps supply sources and destinations.

## Shared slab allocator

Separate mapping ownership from preparation for allocation. The constructor
maps the requested extent. The slab pool owns mappings and caches empty
slabs for reuse. The allocator that takes a slab from the pool
calls `initialize_bump` or `initialize_stable` before using it.

`StableHeap` uses the collectible offset (16 bytes, `value_collectible_ptr_tag`)
for ordinary and dedicated slabs. A separate 32-byte stable size class
preserves offset 24 when copying an exact float to stable storage.
The VM passes the immortal offset (8 bytes,
`value_immortal_ptr_tag`) to its shared, lazily created `BumpHeap`. These
[offsets](value-representation.md#tag-table) encode storage class and value identity.
The VM serializes immortal slab acquisition and byte reservation.
Object construction runs after releasing the mutex. The ordinary and immortal allocators share
one VM slab pool.

Each mapping starts on a 64 KiB boundary. Its first word holds a pointer
to the owning `SlabAllocator` for the lifetime of the mapping, including
cache reuse. Given an object start in a live slab, `SlabAllocator::from_object`
masks off the low address bits and reads that pointer. A dedicated oversized
mapping has only one object at the initial offset. Interior pointers and
addresses of released mappings cannot use this lookup.

Stable heaps initialize slabs in `Stable` mode. Sweep retires dead objects
before publishing reusable slots and returns empty slabs to the pool.
`BumpSpace` records all slabs it acquires
and returns them on explicit release or destruction. The caller must retire
the contents first. Move operations transfer the slab list, allocation state and pool
association together. The VM's immortal allocator holds its slabs until
shutdown.

A newly mapped slab starts `Uninitialized`. The pool hands out and takes back
slabs in that state. Allocation and reclamation methods require an initialized
role. Pool destruction unmaps all remaining slabs.

```cpp
explicit SlabAllocator(size_t mapping_size);
BumpCursor initialize_bump(size_t offset);
void initialize_stable(size_t offset, size_t stride);
```

Initialization derives the first slot from the mapping base and tag offset,
computes the usable bounds, and prepares the metadata for the selected role.
Stable slabs require a positive stride that preserves the pointer tag. Bump
initialization returns a move-only cursor over the usable range.

| Role | Allocation and reclamation |
|---|---|
| `Bump` | Advance the cursor without touching the bitmap. Immortal storage holds whole slabs until shutdown. Moving storage can reuse them after evacuation. |
| `Stable` | Allocate fixed-stride slots and recycle individual slots through an inline free-slot bitmap. |

The cursor advances independently of the slab. The private mode field
lets tests count occupied stable slots across the shared pool without
adding a dispatch to the allocation path.

## Moving heap

Each allocator acquires an ordinary slab on construction. A thread embeds
two young [cursors](../src/memory/bump_cursor.h), each borrowing a VM-owned
`BumpSpace`. The extra cursor retains one additional 64 KiB slab per live
thread. The corresponding old heap retains another per VM.
Old and immortal [heaps](../src/memory/bump_heap.h) embed both the cursor
and its space. The space holds the slab inventory and the identity of the current
ordinary slab. Only the cursor holds its allocation position and limit.

Small reservations advance the cursor inline. On refill, the space accounts
for the used extent of the current slab, including alignment padding, then
installs a fresh range. Requests of at least 32 KiB use a dedicated mapping
and charge the rounded extent immediately without changing the active cursor.
Thread exit adds the final extent to the space's total and discards the
cursor. Collection sums the accounted bytes of every young space and the
active extents of live threads.

Young and old spaces preserve the same two offsets. Young and stable
slab acquisitions charge separate VM-wide 4 MiB budgets. Old and immortal
heaps charge neither. A minor resets only nursery pressure. A full
collection resets both. Cursor advances within a slab incur no charge.
See [pressure accounting](generational-copying-gc-implementation.md#pressure-accounting-and-collection-statistics).

The [evacuation guard](../src/gc/evacuation_sources.cpp) marks each selected
bump slab with its source generation. Destination slabs remain unmarked,
even when they contain objects of the same generation. The guard clears
the marks before any source heap is reset or released.

Worklist evacuation discovers objects through roots and references. The moving
allocation path can therefore omit per-object occupancy updates. Once evacuation
has copied the survivors and completed strong and weak reference repair, the
VM resets each live nursery in place. It keeps the ordinary cursor slab
without charging it again and releases the remaining slabs. The VM
releases all nursery slabs of retired threads. Individual objects need no separate
release step. A minor appends each survivor to the old heap matching its
pointer tag. A full collection evacuates both old heaps into a fresh pair
and retires both source inventories.

## Stable heap

[StableHeap](../src/memory/stable_heap.h) borrows the shared pool. Its caller
serializes access and completes a final sweep before destruction. The VM
retains each stable heap after its allocating thread exits.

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
