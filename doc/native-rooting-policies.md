# Native C++ Rooting Policies

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Thread-local C++ roots for tagged values and VM heap pointers |
| Owning layers | Memory defines typed access and registration lifetimes. ThreadState owns the root inventories. GC visits writable slots. |
| Validated against | `23374973` plus the `Root::borrow()` tests (2026-12-13) |
| Supersedes | N/A |

A native root makes a writable cell visible to the collector. The collector
can replace the pointer in that cell during a safepoint. **Reload from the
cell after re-entry.** A value or pointer extracted earlier is a snapshot.

## Choosing a root

Choose the [public alias](../src/memory/root.h) by the cell's contents,
who owns the storage and when the registration ends.

| Lifetime and storage | Tagged value | Heap pointer |
|---|---|---|
| Own a stack local, destroy in reverse order | `StackRoot<T>` | `StackHeapRoot<T>` |
| Own a cell, unregister in any order | `RegisteredRoot<T>` | `RegisteredHeapRoot<T>` |
| Register an existing cell, unregister in any order | `RegisteredBorrowedRoot<T>` | `RegisteredBorrowedHeapRoot<T>` |
| View an existing cell without registering it | `Borrowed<T>` | `BorrowedHeap<T>` |

Aliases ending in `Root` take an explicit `ThreadState *`. Construction
registers the cell and destruction unregisters it. These objects cannot be
copied or moved. End every registration before destroying its thread.

The value aliases default to [`Value`](../src/object_model/value.h), which
can hold inline values and object references. Use `TValue<U>` for a known
semantic type. The heap aliases default to `HeapObject` and hold nullable
pointers. For example, [`jit::JitCodeObject`](../src/jit/jit_code_object.h)
derives directly from `HeapObject` and needs no conversion to a Python object.

### Stack locals

Use a stack root for a native local that must survive a safepoint. Both
stack aliases share one intrusive LIFO stack per thread. Push and pop
require no allocation or hash lookup.

```cpp
StackRoot<> result(thread, value);
StackRoot<TValue<Float>> number(thread, typed_float);
StackHeapRoot<jit::JitCodeObject> code(thread, jit_code);
```

An owned root initializes its own cell from the supplied value. If resumed
code reads the original variable, write the repaired value back first. For
example, [interpreter re-entry](../src/runtime/interpreter.cpp) saves the
bytecode offset, roots the code object and accumulator, then restores both
and rebuilds the program counter on success and failure.

### Arbitrary removal

Use an owned registration when lifetimes can end out of order. Use a
registered borrow when the original variable must receive collector updates.

```cpp
RegisteredRoot<> retained(thread, value);
RegisteredHeapRoot<jit::JitCodeObject> retained_code(thread, jit_code);

RegisteredBorrowedRoot<> alias(thread, &value);
RegisteredBorrowedHeapRoot<jit::JitCodeObject> code_alias(thread, &jit_code);
```

[ThreadState](../src/runtime/thread_state.cpp) counts registrations by
cell address. Registering the same variable twice creates one map entry
with count two. Reassignment and collector rewrites leave that count intact.
The last unregister removes the entry. Two variables pointing to the same
object require separate entries so the collector can repair both.

Insertion can allocate native memory. The map stores addresses, so growing
the map leaves the cells in place. A borrowed cell must stay initialized,
writable and at a fixed address through the last unregister. Registration
does not extend the storage owner's lifetime.

### Pure borrowing

A pure view stores one pointer and needs no thread. The owner must outlive
the view. Across a safepoint, an independent root or scanner must cover
**that exact cell**. Rooting a copy can keep the object alive while leaving
the viewed pointer stale.

```cpp
StackRoot<> owner(thread, value);
Borrowed<> view = owner.borrow();
auto copy = view;         // Both views address the same cell.
owner = Value::None();    // Both views now read None.
```

Call `root.borrow()` on a mutable stack, registered or registered-borrowed
value root to get a `Borrowed<T>` with the same type. Keep the root alive
through the last use of the view. A temporary root cannot lend its slot.
Use `Borrowed<> view(&value)` for an independently owned external cell.

A [`Member<T>`](../src/object_model/member.h) lvalue, including a const
one, can lend its cell with `member.borrow()`. Include `memory/root.h`
where you call it. The owner must keep the
cell traced and at a fixed address. A borrow into a movable object becomes
invalid if that object moves, even when the owner itself is rooted.

`Borrowed<T>` and `BorrowedHeap<T>` are read-only views of the cell.
You can mutate the referenced object, but only the owner or collector
can replace the contents through their own access paths. Copy construction
preserves the address. Assignment is deleted. A view adds no registration
and cannot keep one alive.

Use `member.borrow().unwrap()` on a populated `Member<Optional<T>>` to
obtain a `Borrowed<T>` over the same cell. Like `Optional::value()`,
`unwrap()` asserts presence in Debug builds. The owner must keep the
optional populated until the last use of the unwrapped view.

Narrow a `Borrowed<>` using the same factories as `TValue<T>`.

```cpp
auto dict = CL_TRY(Borrowed<TValue<Dict>>::from_value_checked(view));
```

`from_value_checked` and `from_value_or_raise` validate the current value.
`from_value_assumed` asserts the type in Debug builds and
`from_value_unchecked` relies on the caller's proof. All four preserve the
original cell, so the typed view follows collector rewrites. The owner and
any writable aliases must preserve the narrowed type until the last use
of the typed view.

Use `raw_borrow()` to pass a `Borrowed<TValue<T>>` as a `Borrowed<>`.
It copies the view without loading the cell, so the result follows collector
rewrites. Calling it on a `Borrowed<>` returns the same view. For a snapshot of
the current value, use `raw_value()`.

### Borrowing a C API handle

In the [extension layer](../src/api/extension_handle.h), use a live view
when a native call needs to read a handle again after managed re-entry.

```cpp
auto input = borrow_handle(handle);
// After managed re-entry, read the current contents.
Value current = input.value();
```

`borrow_handle` returns `Borrowed<>` over the original `Value` cell.
`resolve_handle(handle)` returns a snapshot. Both require a valid handle.
Keep existing sentinel checks and discard the view before the originating
native call returns. [Indirect native handles](indirect-native-handles.md)
describes how argument slots, fixed frame cells and overflow chunks stay
visible to the collector.

## Typed access and storage

[`Root<T, Policy>` and `HeapRoot<T, Policy>`](../src/memory/root.h) each
contain one storage policy. Only the eight aliases supply default template
arguments. All four policies support reads.

| Operation | Value wrapper | Heap wrapper |
|---|---|---|
| Read | `value()`, `operator*`, conversion to `T` | `get()`, `extract()`, `operator->`, conversion to `HeapPtr<T>` |
| Assign (registered and stack roots only) | `T` | `T *`, `HeapPtr<T>` or `nullptr` |
| Other access | `raw_value()`, `extract()` when supported by `T` | Explicit boolean conversion and null comparisons |

Owned heap roots can start null. Owned value roots require an initial
value unless `T` is default-constructible and distinct from `Value`.
Borrowing requires a real cell address even when the stored pointer is null.

The [storage policies](../src/memory/root_policy.h) keep ownership and
registration separate from typed access.

- `StackOwned` starts with an inline cell followed by a thread pointer
  and the previous node. One non-templated node serves both type families.
- `RegisteredOwned` starts with the same cell followed by the thread
  pointer. The cell's address is the registration key.
- `UnregisteredBorrowedStorage<Slot>` stores a `const Slot *`.
  `RegisteredBorrowedStorage<Slot>` stores a `Slot *` and a thread pointer.

The inline cell is a one-word union of `Value` and `HeapObject *`.
Construction selects the active member before registration. The wrapper
uses only the matching internal accessor, `value_slot()` or `heap_slot()`.
Value wrappers store `raw_value()` and reconstruct `T` on read. Heap
wrappers store a base pointer and recover the declared subtype on read.

The public constructor requires the exact external type, e.g. `TValue<U> *`
for a `TValue<U>` cell. A pure value view stores the address of the actual
`Value` inside that cell or the owning root. It reconstructs `T` on reads.
A pointer variable of type `U *` requires a
`U **`. Never reinterpret a derived pointer variable as `HeapObject **`.

## What the collector sees

[Native root enumeration](../src/memory/native_root_slots.h) visits the
stack newest first, then each distinct registered address once. Map order
has no semantic significance. The walk is synchronous. Do not mutate the
inventories, allocate managed objects, re-enter the VM or reach a nested
safepoint during the walk.

[`HeapReferenceSlot`](../src/memory/heap_reference_slot.h) copies the
word at each writable address into an integer and checks the
[pointer tags](../src/object_model/value_tags.h). Inline values and null
pointers produce no edge. Both pointer representations use the same tagged
heap address. The collector can rewrite the pointer bytes in place without
reading an inactive union member.

[Root tests](../tests/test_root.cpp) cover registration and aliasing.
[Collection tests](../tests/test_gc_mark_phase.cpp) exercise repeated
movement. [Interpreter tests](../tests/test_interpreter.cpp) and
[native module tests](../tests/test_native_module_build.cpp) verify that
resumed code reads the rewritten cells.
