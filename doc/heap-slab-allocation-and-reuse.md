# Heap Slab Allocation and Reuse

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Heap slab allocation, accounting, reclamation, release, and reuse |
| Owning layers | Allocator, heap metadata, tracing, and safepoints |
| Validated against | Slab pool and full collection tests |
| Supersedes | N/A |

The VM shares one [SlabPool](../src/memory/slab_pool.cpp) across allocators.
Each allocator borrows mappings, prepares them for one role and decides when
their contents can be discarded. The pool owns the mappings for their entire
lifetime. The [GC heap design](gc-heap.md) describes stable slot reuse and
evacuation. This contract covers their common storage.

## Allocation architecture

| Allocator | Slab role | Discovery and release |
|---|---|---|
| `YoungBumpAllocator` and `BumpHeap` | `Bump` | The space records all slabs. Its owner retires their contents before bulk release. |
| `StableHeap` | `Stable` | Size classes and dedicated slabs. Sweep can reclaim individual slots or return empty slabs. |

The VM uses `YoungBumpAllocator` for young storage, `BumpHeap` for old and
immortal storage, and `StableHeap` for collectible objects that must stay
in place.

### Mapping and reuse

[SlabAllocator](../src/memory/slab_allocator.cpp) owns one mapping. Its
constructor checks the pointer-distance limit before mapping. Ordinary slabs
are 64 KiB. Every mapping, including a dedicated one, starts on a 64 KiB
boundary. The logical length of a dedicated slab can differ from that alignment.

`acquire_slab` hands out an uninitialized slab. The borrower calls
`initialize_bump(offset)` or `initialize_stable(offset, stride)` before
allocation. A mode stays fixed
until deinitialization. The pool serializes acquisition and return. Ordinary
allocation within a current slab takes no pool lock.

Before `return_empty_slab`, end collection participation and deinitialize
the slab. The [pool](../src/memory/slab_pool.h) indexes owned mappings by
slab address for expected constant-time removal. The initial cache limit is
`4 * DefaultAllocationBudget / DefaultSlabSize` mappings of its configured
size (256 slabs or 16 MiB by default). Before retiring the sources of a full
collection, set the limit to the larger of this floor and the number of
pool-sized slabs in the new old heap. Each `BumpSpace` tracks that count as
it acquires and releases slabs, so setting the target needs no heap walk.
Trim excess cached slabs immediately.
This lets repeated full collections reuse a destination heap while bounding
retention by the most recent full collection. Minor collections leave the
limit unchanged. Each live nursery separately keeps its reset cursor slab.
The pool reuses the newest first and evicts the oldest on overflow. It
releases other sizes immediately. A cached mapping can change roles on its next acquisition.
At shutdown the pool unmaps remaining slabs. It does not run object teardown.

### Slab lookup

[SlabAllocator::from_object](../src/memory/slab_allocator.h) rounds a known
live object start down to the mapping boundary and reads the slab pointer
stored in the first word. Both tag offsets leave room for this pointer. Every
object starts within the first 64 KiB because a larger mapping contains just
one object at the initial offset. The pointer survives pool reuse.

Never use this operation to validate an arbitrary address, an interior pointer
or a stale reference. The [evacuation guard](../src/gc/evacuation_sources.cpp)
uses this lookup to read the source generation recorded on each selected
bump slab. The guard clears that state before any slab returns to the pool.

## Stable slot accounting

`SlabPool::stable_allocated_slots_for_testing()` reports current occupancy
across stable slabs. Each slab subtracts the number of free bits in the
active words of its installed bitmap from its slot count. Scratch marks
affect the result only when sweep publishes the new bitmap. Bump and
uninitialized slabs contribute zero.

Call this helper while the heaps are quiescent. The pool lock protects the
slab inventory, but allocation can change a bitmap without taking that lock.
The count measures occupied slots at the instant of inspection. A slot freed
and reused between observations leaves the count unchanged.
