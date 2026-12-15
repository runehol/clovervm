# Generational write barriers

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Proposed |
| Implementation | Partial |
| Scope | Mutator stores, construction and publication of traced heap edges |
| Owning layers | Allocators finalize placement, mutators protect stores, and the collector scans and retires remembered records |
| Validated against | `ae8aaa74` (2026-12-15) |
| Supersedes | N/A |

The [remembered set](../src/gc/remembered_set.h) already supports recording
and clearing owners. The construction protocol and pre-store helpers below
are proposed. [CloverLint](../tools/cloverlint/DESIGN.md#generational-write-barriers-proposed)
describes how to check this contract statically.

## Store invariant

**Before installing a young reference in a traced slot of an old object,
ensure the owner is remembered.** The owner is the object whose scanner
visits the destination slot, even when the write goes through an alias.
A direct assignment is safe if the owner is young or already remembered,
or the child is known to be old, null or immediate. Scalar writes and
stack-local wrappers create no heap edge.

One record covers all traced slots of that owner. The
[minor collector](generational-copying-gc.md#generational-barriers-and-minor-collection)
scans remembered owners, promotes surviving young objects and clears the
records after strong tracing and weak repair. A possible collection ends
the caller's right to rely on a previous check. An owner may have been
promoted or its record cleared.

## Allocation metadata and relocation

Mutators must never copy allocation metadata between heap objects.
Generation and remembered-set membership belong to the individual
allocation. Copying an `OldRemembered` header would let a destination
skip its next barrier even though the set contains only the source.
Copy payload fields under the ordinary store rules.

Only the collector may relocate whole objects between heaps. After
[copying the object bytes](../src/memory/heap_object_copy.h), the
[collector](../src/gc/evacuation_destinations.cpp) establishes the
destination's generation and mobility and is responsible for any required
remembered-set bookkeeping before mutators resume.

## Ordinary allocation contract

The proposed [`HeapHeader`](../src/object_model/heap_header.h) starts
`Young` during C++ construction. The allocator must keep the object private
and prevent collection until it finalizes placement. The constructor can
initialize the object's own slots without barriers. Writes to other,
published objects still follow the ordinary store rules.

After successful construction, [`ThreadState`](../src/runtime/thread_state.h)
leaves nursery objects `Young`. For stable storage it sets the non-moving
bit and transitions the owner to `Old` before deciding whether to record
it. Recording appends the owner to the remembered set and changes its
state to `OldRemembered`. Never register a partially constructed object.

The allocator and CloverLint share a compile-time property of the concrete
type, `may_initialize_young_references`. It defaults to `true`. A type can
opt out only if every applicable C++ constructor, including base and
member initialization, leaves no traced edge to a young object at return.
Include indirect allocations such as a container's backing storage.
A `Shape *` alone cannot create a young edge because shapes are always old.

| Ordinary placement | Trait true (default) | Trait false |
|---|---|---|
| Nursery | `Young` | `Young` |
| Stable | `OldRemembered` | `Old` |

For example, [`String`](../src/builtin_types/str.h) can declare
`static constexpr bool may_initialize_young_references = false;`.
Its C++ constructors install an old or null shape, null overflow storage,
an immediate length and inline characters. A stable string therefore
skips the remembered set at allocation. A Python string subclass may
later acquire overflow storage in `__init__`. Installing that pointer is
an ordinary mutator store. An unremembered old string receiving young
storage needs a barrier, even before the first collection.

`Mobility` constrains placement. A movable type permits nursery allocation
but does not require it. A future allocator could place a large instance
directly in stable storage under the same contract. Size thresholds and
large-object routing are deferred. Explicit immortal allocation follows
the separate publication rule below.

## Immortal allocation

[Immortal allocation](../src/runtime/virtual_machine.h) guarantees storage
lifetime. An immortal object can still point into the nursery. Finalize
its header as old and non-moving before publication. If construction can
leave a young edge, remember the owner before a minor collection can see
it, or prove that no such edge remains. The ordinary allocator's default
remembering guarantee does not apply.

An interned string can skip recording under the construction exemption.
In contrast, constructing the immortal `sys.path` list with a nonzero
size can allocate a young backing. Even if every element is immortal,
the list still owns a pointer to that young backing. Subsequent writes
follow the same store rules as writes to other old owners.

## Mutator API

Use an inline C++20 template for an ordinary field store. Overload it for
[`Member<T>`](../src/object_model/member.h) and
[`MemberHeapPtr<T>`](../src/object_model/heap_ptr.h). Pass a pointer
to the member so the helper derives the slot from the owner it checks.
The class can form a pointer to its private field without granting the
helper friendship.

```cpp
enum class BarrierStrategy { OwnerFirst, ChildFirst, OwnerOnly };

// Illustrative tagged overload. The pointer overload takes T * as the child.
template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst,
          class Owner, class T>
inline void barrier_store(ThreadState *thread, Owner *owner,
                          Member<T> Owner::*field,
                          std::type_identity_t<T> value)
{
    ensure_write_barrier<strategy>(thread, owner, value);
    owner->*field = value;
}
```

Evaluate the child once. Convert it to the slot's type before checking it.
The barrier and assignment must neither safepoint nor re-enter the VM.
Evaluate potentially safepointing expressions before taking snapshots
of the owner and child. A barrier cannot repair an already stale argument.

```cpp
barrier_store(thread, this, &Node::name_, name);
barrier_store<BarrierStrategy::ChildFirst>(thread, this, &Node::next_, next);

// Several stores of the same child.
ensure_write_barrier(thread, this, a);
first_ = a;
second_ = a;

// Several different children, with no intervening safepoint.
ensure_write_barrier(thread, backing);
for(size_t i = 0; i < count; ++i)
    elements[i] = values[i];
```

The child-taking check guarantees safety for repeated stores of that
same child into the same owner. If the child is old, the owner may still
be unremembered. If the child is young, the owner must now be young or
remembered, so other children are safe too. The owner-only check gives
that stronger guarantee regardless of the child.

## Strategies and ordering

Select the strategy with `if constexpr` in the shared pre-store helper.
The two-argument overload `ensure_write_barrier(thread, owner)` performs
the owner-only check. The child-taking overload and `barrier_store` default
to `OwnerFirst`. All strategies use the same recording operation.

| Strategy | Fast exit | Guarantee on return |
|---|---|---|
| `OwnerFirst` | Skip child decoding if the owner is young or already remembered. Otherwise skip inline, null and old children. | This owner and child are safe together. |
| `ChildFirst` | Skip the owner check for an inline, null or old child. Otherwise check the owner. | Same pair guarantee. |
| `OwnerOnly` | Skip young and already remembered owners. Never inspect the child. | Any child is safe for this owner. |

Choose the check order from measured workloads. `OwnerOnly` can trade
extra remembered-set scanning for fewer checks. It requires no assumption
about the child's age. When recording is necessary, the owner is exactly
`Old`. Call `record_unremembered_owner` once to append it and transition
it to `OldRemembered`.

The existing [`RememberedSet::record_store`](../src/gc/remembered_set.h)
has an **after-store** contract. Keep that ordering distinct. The proposed
helpers establish safety **before** writing. A later call to `record_store`
does not by itself justify an earlier unchecked write.

## Backing storage and bulk stores

For [list](../src/builtin_types/list.h) growth, identify two destinations
in [`ValueArray::reserve`](../src/object_model/vm_array.h).

1. The [new backing](../src/object_model/vm_array_backing.h) owns the
   copied element slots. Use the fresh allocation guarantee if it applies.
   Otherwise ensure the backing is remembered once before copying a range
   that may contain young references.
2. The list owns the field receiving the new backing pointer. Check the
   list against the new backing independently. A young backing can accept
   every element directly and still require remembering the old list.

The same ownership rule applies to append, writes through element pointers
and bulk copies. An owner-only check covers a batch while the destination
owner stays the same and no safepoint intervenes. If storage changes or a
call can collect, reacquire the destination and establish safety again.
