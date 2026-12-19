# Heap Object Metadata

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Heap record headers, GC state, layout identity, and object sizing |
| Owning layers | Heap objects, native layout descriptors, allocator, and reclamation |
| Validated against | Stage 8j.6c header, descriptor and overflow tests (2026-12-13) |
| Supersedes | N/A |

This document describes the current heap object metadata shape. The older
packed `HeapLayout` word and expanded-header scheme have been removed.

## HeapObject Header

[HeapObject](../src/object_model/heap_object.h) contains a private eight-byte
[HeapHeader](../src/object_model/heap_header.h). Access its fields through the
named methods. The transitional layout in address order is as follows.

| Bytes | Normal header |
|---|---|
| 0 | NonMoving, reserved forwarding tags, spare bits |
| 1 | Native layout ID used for descriptor dispatch |
| 2 | Generation, initially `Young` |
| 3 | Reserved, initialized to zero |
| 4–7 | Unsigned property slot count |

The [header contract](gc-object-header.md) specifies the destructive forwarding
encoding and the source generation preserved in a forwarding word.

The property slot count describes the initialized inline prefix for
`Instance` and the full capacity for `OverflowSlots`. Property presence
remains in `Shape`.

## Python-Visible Object Header

[Object](../src/object_model/object.h) extends `HeapObject` with two
adjacent references, `Shape *shape` and
`MemberHeapPtr<OverflowSlots> overflow_storage`. The shape supplies class
identity and property locations. Growing overflow storage replaces the
backing reference on the owner.

`InlineSlotObject` extends `Object` for layouts with inline property storage.
Use the layout's initialized slot range when scanning. For example, an
`Instance` can reserve more inline space than it has initialized.

## Reference Metadata

`NativeLayoutId` selects the reference descriptor. Static, SMI-counted and
property-counted spans describe contiguous cells. Custom scanners visit
additional cells or provide the complete scan for a custom-only layout.
The optional native destructor belongs to the enclosing layout descriptor.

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

The native layout ID selects one descriptor containing reference and size
metadata. The [layout query](gc-copying-adapter-readiness.md) distinguishes
reservation size from the initialized bytes available to copy.

## Slab Visibility

Plain bump slabs have no
per-object occupancy tracking. Stable slabs reserve a slot by clearing its
free bit before construction. Their separate scratch bitmap tracks liveness
during a collection. See [slab allocation and reuse](heap-slab-allocation-and-reuse.md).
