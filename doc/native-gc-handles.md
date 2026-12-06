# Native C++ Handles for Moving GC

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Not started |
| Scope | Typed native C++ handles, safepoint discipline, and the `list.sort` integration |
| Owning layers | Native roots, object model, runtime calls, and native extension API |
| Validated against | `21730efa` (2026-12-06) for the current root, C handle, and list sort paths |
| Supersedes | N/A |

## Slots and handles

Native C++ code that needs an object across a safepoint keeps a handle to a
rooted `Value` slot. The slot has a stable address. When the collector moves the
object, it rewrites the slot. A handle continues to refer to the same object
for its lifetime. The object's address can change through relocation and its
contents can change through ordinary mutation.

Prefer to borrow an existing managed frame slot or an existing `clover_handle`.
When native code needs to keep a value live and has no suitable slot to borrow,
use a `Root` registered in the thread's native root list. That list
lets the collector visit native cells directly. Managed frame slots are
already visible through the frame walker.

The typing layer is [`Value`, `TValue`, `Optional`, and `TValueTraits`](../src/object_model/typed_value.h).
[`Owned<T>` and `Member<T>`](../src/object_model/owned.h) already take those
value types as payloads and add refcount ownership. Use the same payloads for
the new handles. `Value` is untyped, `TValue<List>` is a known list, and
`Optional<TValue<List>>` can represent a list or `None`. A typed handle
establishes its type at construction or when an existing borrow is narrowed.
The check applies to the slot's referent for the lifetime of the borrow.
Relocation preserves that invariant, so reads need no repeat type check.

`Owned<T>` and `Member<T>` remain in use while CloverVM relies on deferred
refcounting. The plan is to retire those wrappers when refcounting is retired.
The new handles reuse the value typing layer and use collector-visible slots
for rooting. `Root<T>` owns the slot and its registration.

```cpp
template <typename T>
class Borrowed
{
public:
    T value() const;
    // operator->() is available when T extracts to an object pointer.

private:
    const Value *slot_;
};

template <typename T>
class Root
{
public:
    Root(ThreadState &thread, T value);
    explicit Root(T value);  // Uses active_thread().

    T value() const;
    operator Borrowed<T>() const &;
    operator Borrowed<T>() const && = delete;

private:
    Value slot_;
    ScopedRoot root_;
};
```

Both handle classes carry the type in their template parameter `T`. The slot
stores a plain `Value`. Each call to `value()` loads the slot and forms a fresh
`T` using `T::from_value_unchecked`. For example, calling `value()` on a
`Borrowed<TValue<Dict>>` returns a fresh `TValue<Dict>` without repeating
the type check. That `TValue<Dict>` is a snapshot of the slot at the time of
the read. After a safepoint, read through the handle again.

`Borrowed<T>` is one pointer. A copy borrows the same slot. The owner
keeps the slot live for the entire borrow. The handle API exposes read access
to the slot. A different referent requires a new handle.

`Root<T>` owns its slot and registers it with the thread through
[`ScopedRoot`](../src/memory/scoped_root.h). It is noncopyable and nonmovable.
The cell is initialized before registration and stays at the same address
until deregistration. These are scoped, thread-local registrations and follow
`ScopedRoot`'s reverse destruction order. Use the explicit `ThreadState &`
constructor when the caller already has the thread. The convenience constructor
requires an active thread.

## Borrowing from C

The internal C API bridge converts a valid `clover_handle` to
`Borrowed<Value>` over its existing slot. The borrow ends within the
active extension call.

`TValue` converts a loaded `Value`. A slot-preserving conversion adds the
step of constructing a typed borrow over the original slot after those same
checks. Use `TValueTraits<U>::is_instance` for a try conversion that treats
mismatch as an ordinary branch. Reuse `TValue<U>::from_value_checked` or
`from_value_or_raise` for the corresponding exception behavior, and
`from_value_assumed` for the debug assertion after the caller has established
the type. The successful conversion carries forward the slot address, with
subsequent reads using the established type.

Managed frame cells and cells in stable-heap `HandleChunk` objects both meet
the address requirement. The active native frame roots the first overflow
chunk, and each chunk links to its successor. The collector scans and rewrites
the references inside the chunks when their referents move. Stable allocation
is a property of the chunks. The objects referenced by their cells can move.
The [C handle storage contract](indirect-native-handles.md) describes the
existing frame layout, chunk links, and refcounting rules.

## Using handles in native operations

An object operation that can safepoint is a free function taking borrowed
handles for its receiver and other live operands. A leaf method that cannot
safepoint can still use a raw `this` pointer. Calling such a method through
`handle->` loads the current receiver. Evaluate arguments that might safepoint
in a preceding statement, since C++ can resolve the receiver before evaluating
the arguments.

Leaf code can load several operands once and use ordinary C++ pointers or
references. Those pointers, including pointers into object storage, are valid
only until the next potential safepoint. Keep handles across that boundary and
use them for subsequent access. The API relies on that caller contract.

When native code enters Python, the call bridge must load the operands for
publication into the managed call frame before a safepoint can invalidate
those loads. If setup can safepoint, it keeps the handles and loads from them
after setup. A fresh load after reentry recovers the object's location.
Callback-induced changes to its contents follow the operation's own mutation
rules.

## First consumer: `list.sort`

The [current native sort](../src/builtin_types/list.cpp#L658) swaps the
receiver's storage into a temporary list, calls a trusted Python helper, and
then swaps the storage back. The [Python helper](../src/bootstrap/builtin_implementations.py#L363)
owns key extraction, comparisons, and the sort itself.

```cpp
[[nodiscard]] Value list_sort(ThreadState &thread,
                              Borrowed<TValue<List>> self,
                              Borrowed<Value> key,
                              Borrowed<TValue<Function>> sort_items,
                              bool reverse)
{
    Root<TValue<List>> original(thread, thread.make_object_value<List>());
    bool enclosing_mutated = self->detach_for_sort(original.value().extract());

    Value result = call_sort_items(thread, sort_items, original, key, reverse);

    bool mutated = self->restore_after_sort(original.value().extract(),
                                            enclosing_mutated);
    if (result.is_exception_marker())
        return result;
    if (mutated)
        return thread.set_pending_builtin_exception_string(
            L"ValueError", L"list modified during sort");
    return Value::None();
}
```

Before entering `list_sort`, the native entry establishes borrows for the
receiver, helper, and `key`, using existing slots where available and native
roots for inputs passed by value without a slot to borrow. The newly allocated
temporary uses a `Root`. The two leaf methods swap storage and save
or restore the mutation flag. After Python returns, the receiver and temporary
list are both reloaded from their slots. Restoration runs on success and
failure, discards callback-created receiver contents, and preserves the
enclosing sort's mutation flag. A callback exception takes precedence over
the mutation error.

## Verification

First, verify that the thread enumerates the owning cell and that a borrow
made before a collector rewrite reads the replacement address. Check that
scope exit removes the root and that C conversion borrows the original cell.
Check that narrowing preserves that cell and that a try mismatch leaves
pending exception state alone. Exercise both frame and stable overflow cells
when verifying the C path.

For the list sort relocation test, have a Python callback trigger a moving
collection while leaving the receiver untouched. Record the receiver and
temporary list addresses before collection and verify that both addresses
changed. After sort returns, verify that the receiver contains the expected
sorted contents. Keep the existing basic, protocol, mutation, and exception
checks.
