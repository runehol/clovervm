# Heap Slab Allocation and Reuse

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Heap slab allocation, accounting, reclamation, release, and reuse |
| Owning layers | Allocator, heap metadata, tracing, and safepoints |
| Validated against | Slab cache and nursery reset at `b47c67f1` |
| Supersedes | N/A |

The VM shares one [SlabPool](../src/memory/slab_pool.cpp) across allocators.
Each allocator borrows mappings, prepares them for one role and decides when
their contents can be discarded. The pool owns the mappings for their entire
lifetime. The [GC heap design](gc-heap.md) describes stable slot reuse and
evacuation. This contract covers their common storage.

## Allocation architecture

| Allocator | Slab role | Discovery and release |
|---|---|---|
| `BumpHeap` | `Bump` | The heap records all slabs. Its owner retires their contents before bulk release. |
| `StableHeap` | `Stable` | Size classes and dedicated slabs. Sweep can reclaim individual slots or return empty slabs. |

The VM uses `StableHeap` for collectible objects and `BumpHeap` for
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
the slab. The [pool](../src/memory/slab_pool.h) indexes owned mappings by
slab address for expected constant-time removal. The pool caches up to
`4 * DefaultAllocationBudget / DefaultSlabSize` mappings of its configured
slab size. At 64 KiB per slab, 256 empty slabs cover 16 MiB. Each live
nursery separately keeps its reset cursor slab. The pool reuses the newest first and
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
sources for one collection.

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
