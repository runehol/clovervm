# Generational write barriers

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted for mutator stores. Bootstrap changes remain proposed. |
| Implementation | Construction and pre-store barriers feed VM minor collections. Bootstrap restrictions below remain proposed. |
| Scope | Mutator stores, construction and publication of traced heap edges |
| Owning layers | Allocators finalize placement, mutators protect stores, and the collector scans and retires remembered records |
| Validated against | Runtime barriers and collection at `b47c67f1` |
| Supersedes | N/A |

The [pre-store helpers](../src/gc/write_barrier.h) record qualifying owners
in the mutating thread's [remembered set](../src/gc/remembered_set.h).
Debug builds also check that embedded fields belong to their owners.
Both automatic and explicitly requested minor collections consume
remembered records. The bootstrap policy below remains proposed.
[CloverLint](../tools/cloverlint/DESIGN.md#generational-write-barriers)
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

[`HeapHeader`](../src/object_model/heap_header.h) starts
`Young` during C++ construction. The allocator must keep the object private
and prevent collection until it finalizes placement. The constructor can
initialize the object's own slots without barriers. Writes to other,
published objects still follow the ordinary store rules.

After successful construction, [`ThreadState`](../src/runtime/thread_state.h)
leaves nursery objects `Young`. Stable and immortal allocations set the
non-moving bit.
`record_new_owner()` appends owners that may initialize young references
and transitions them directly from `Young` to `OldRemembered`. Exempt
allocations transition directly to `Old`.
Never register a partially constructed object.

The allocator and CloverLint share a compile-time property of the concrete
type, `may_initialize_young_references`. It defaults to `true`. A type can
opt out only if every applicable C++ constructor, including base and
member initialization, leaves no traced edge to a young object at return.
Include indirect allocations such as a container's backing storage.
A `Shape *` alone cannot create a young edge because shapes are always old.

| Placement | Trait true (default) | Trait false |
|---|---|---|
| Nursery | `Young` | `Young` |
| Stable or immortal | `OldRemembered` | `Old` |

[`Float`](../src/builtin_types/float.h), [`BigInt`](../src/builtin_types/bigint.h)
and [`String`](../src/builtin_types/str.h) declare
`static constexpr bool may_initialize_young_references = false;`.
The numeric layouts add only scalar data to the base object.
The string constructors install an old or null shape, null overflow storage,
an immediate length and inline characters. A stable string therefore
skips the remembered set at allocation. A Python string subclass may
later acquire overflow storage in `__init__`. Installing that pointer is
an ordinary mutator store. An unremembered old string receiving young
storage needs a barrier, even before the first collection.

`Mobility` constrains placement. A movable type permits nursery allocation
but does not require it. A future allocator could place a large instance
directly in stable storage under the same contract. Size thresholds and
large-object routing are deferred.

## VM bootstrap

Use ordinary allocation throughout bootstrap, including Python code that
runs during initialization. Movable objects start in the nursery and types
that require stable addresses use stable storage. The usual store rules
apply throughout. VM ownership alone grants no exemption. For example,
`sys.path` and its backing use ordinary allocation even if the list is
expected to live until teardown.

After successful initialization, release temporary bootstrap roots and
ensure every persistent VM reference is visible to the collector in a
slot it can update. Run one
[full collection](generational-copying-gc.md#full-movement-before-generations)
before handing control to the embedder or running user code. This reclaims
temporary bootstrap garbage, promotes surviving nursery objects, repairs
references and sweeps unreachable stable objects. Retire remembered records
as part of full collection so normal execution starts with an empty nursery
and empty remembered sets. Reload movable references from their roots.

## Immortal allocation

The VM creates a dedicated immortal remembered set alongside its per-thread
sets. After construction, the VM reacquires the immortal allocator mutex
to record non-exempt owners. This keeps recursive construction outside the
lock. Recording requires no active thread. Interned strings skip recording.

The proposed policy reserves immortal storage for canonical objects allocated by an intern
store. Keep the allocation primitive private to the interning path and
remove the [generic VM factories](../src/runtime/virtual_machine.h) from
the public interface. The rule applies during bootstrap and afterwards,
including native module registration.

The VM interns the [empty validity-cell backing](../src/object_model/weak_validity_cell_array.h)
in one slot keyed by zero capacity. It has no outgoing references and
requires no remembered record at construction. A class or module starts
with this immutable backing. First attachment allocates a private young
backing and publishes it with the enclosing owner's barrier. Reuse and
append check the backing's barrier even though the elements are weak.
Clearing keeps private storage for reuse.

Strings are the first such objects. Within a VM, every immortal string
with the same contents must have the same address. After a pointer mismatch,
[`string_eq`](../src/builtin_types/str.h) can therefore return false when
both operands carry the immortal tag. Constructing a duplicate through a
generic allocator would make that comparison incorrect.

Finalize interned objects as old and non-moving before publication.
Interned strings qualify for the construction exemption. A future intern
store for another type must define its canonical key and ensure any young
edges are covered at publication. Immortal owners still participate in
tracing and repair of outgoing references. Later stores follow the same
rules as for other old owners.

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
template <BarrierStrategy strategy,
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
barrier_store<BarrierStrategy::OwnerFirst>(thread, this, &Node::name_, name);
barrier_store<BarrierStrategy::ChildFirst>(thread, this, &Node::next_, next);

// Several stores of the same child.
ensure_write_barrier<BarrierStrategy::OwnerFirst>(thread, this, a);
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

### Embedded fields

An embedded structure has no heap header of its own. Pass the containing
`HeapObject *` separately when installing a reference in one of its fields.
The five-argument overloads take a pointer to the embedded
structure and a pointer to its member. The heap owner supplies the header
for the barrier. The embedded structure supplies the destination address.

```cpp
// Inside ValueArray<T>::reserve, after copying the elements.
barrier_store<BarrierStrategy::OwnerFirst>(
    thread, owner, this, &ValueArray::backing, new_backing);
```

```cpp
template <BarrierStrategy strategy,
          class Embedded, std::derived_from<HeapObject> T>
inline void barrier_store(ThreadState *thread, HeapObject *owner,
                          Embedded *embedded,
                          MemberHeapPtr<T> Embedded::*field,
                          std::type_identity_t<T *> value)
{
    assert(is_embedded_in(owner, embedded));
    ensure_write_barrier<strategy>(thread, owner, value);
    embedded->*field = value;
}
```

The tagged overload takes `Member<T> Embedded::*` and
`std::type_identity_t<T>` with the existing `IsValueLikeConcept` constraint.
Both overloads convert the child once, before the check. All three
strategies have the same effects as for direct fields.

The caller must supply the live heap object whose scanner visits the slot.
The member pointer ties the field to the embedded type. In debug builds
`is_embedded_in` checks that the entire embedded structure lies within the
owner. It cannot establish that the scanner visits the field.

- Obtain the owner's static byte size from the
  [native layout descriptor](../src/memory/native_layout_descriptor.h)
  using the layout ID installed by the `HeapObject` base constructor.
  This works during member construction once the base is initialized.
  Reject custom-size layouts without invoking a size callback that could
  read uninitialized fields.
- Use `sizeof(Embedded)` for the member extent. Reject null pointers,
  an address below the owner, or an extent larger than the owner. Then
  require the byte offset to be at most the owner size minus that extent.
  This avoids forming an overflowing end address.
- Keep descriptor access in an out-of-line debug helper. Put the whole
  check inside `assert` so release builds need no layout lookup. No owner
  pointer is stored in the array. ValueArray and RawArray keep their size and
  capacity inline. WeakValidityCellArray keeps both on the backing so weak
  repair can update the length independently of the enclosing owner.

Pass the owner through operations that can replace a backing pointer,
including append and resize paths that can call `reserve`. For example,
`List` passes `this` to its `ValueArray`. A nested
[`FunctionKeywordRemap`](../src/bytecode/code_object.h) forwards the
`CodeObject` owner to both its `ValueArray` and its `RawArray`. Even a
raw byte or integer array holds a traced backing pointer. A swap needs
both owners, one for each destination. An element-only update needs
only the backing object that owns the element slots.

## Strategies and ordering

Select the strategy with `if constexpr` in the shared pre-store helper.
The two-argument overload `ensure_write_barrier(thread, owner)` performs
the owner-only check. The child-taking overload and `barrier_store` require
an explicit strategy so each call site shows which check runs first.
All strategies use the same recording operation.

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
