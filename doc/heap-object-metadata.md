# Heap Object Metadata

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Heap record headers, lifecycle metadata, layout identity, and object sizing |
| Owning layers | Heap objects, native layout descriptors, allocator, and reclamation |
| Validated against | Relevant allocator and collector contracts at `1ee26bd2` (2026-12-12) |
| Supersedes | N/A |

This document describes the current heap object metadata shape. The older
packed `HeapLayout` word and expanded-header scheme have been removed.

## HeapObject Header

[HeapObject](../src/object_model/heap_object.h) contains a private eight-byte
[HeapHeader](../src/object_model/heap_header.h). Access its fields through the
named methods. The transitional layout in address order is as follows.

| Bytes | Normal header |
|---|---|
| 0 | Generation, NonMoving, reserved forwarding tags, spare bit and RC lifecycle |
| 1 | Native layout ID used for descriptor dispatch |
| 2–3 | Auxiliary count for layouts such as instances and array backings |
| 4–7 | Signed reference count |

The [header contract](gc-object-header.md) specifies the destructive forwarding
encoding used in isolated copying and the proposed RC-free layout. Production
RC reads only normal headers. Managed frame cells are borrowed roots. Native
owners and owning heap fields contribute to the reference count.

The auxiliary count is physical layout metadata. Semantic information, such as
which attributes exist on an object, remains in `Shape`.

## Python-Visible Object Header

[Object](../src/object_model/object.h) extends `HeapObject` with two
adjacent references, `Shape *shape` and
`MemberHeapPtr<OverflowSlots> overflow_storage`. The shape supplies class
identity and property locations. Growing overflow storage replaces the
backing reference on the owner.

`InlineSlotObject` extends `Object` for layouts with inline property storage.
Use the layout's initialized slot range when scanning. For example, an
`Instance` can reserve more inline space than it has initialized.

## Release Metadata

Owned-reference release is not encoded in the heap object header. It is described
by native-layout release descriptors keyed by `NativeLayoutId`:

- `StaticSpan`
- `DynamicSmiSpan`
- `DynamicAuxSpan`
- `CustomRelease`

Static and dynamic spans describe one contiguous `Value` cell range to clear and
release. Custom release callbacks handle layouts whose ownership cannot be
described as a simple span, such as `CodeObject` and `Shape`. Independent,
optional destruction callbacks run after release to tear down native resources
without further managed-reference releases.

See [Native Layout Descriptors](native-layout-descriptors.md) for the descriptor
contracts and declaration macros.

## Object Size Metadata

Allocation size is computed by concrete type:

```cpp
sizeof(T)                     // static-size layouts
T::allocation_size_for(...)   // dynamic/custom-size layouts
```

For already-allocated opaque objects, the runtime can call:

```cpp
object_size_in_bytes(const HeapObject *obj)
```

The native layout ID selects one descriptor containing release and size
metadata. The [layout query](gc-copying-adapter-readiness.md) distinguishes
reservation size from the initialized bytes available to copy.

## Slab Visibility

Only tracked bump slabs publish constructed object starts in a valid-object
bitmap. The thread-local allocator sets the bit after construction and header
setup. RC reclamation clears it after teardown. Plain bump slabs have no
per-object occupancy tracking. Stable slabs reserve a slot by clearing its
free bit before construction. Their separate scratch bitmap tracks liveness
during a collection. See [slab allocation and reuse](heap-slab-allocation-and-reuse.md).
