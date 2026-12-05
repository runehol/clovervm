# Indirect Native Handles

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Call-scoped native handles, root publication, overflow storage, and relocation |
| Owning layers | Native extension API, managed frames, thread state, and memory management |
| Validated against | `6a48e2a1` (2026-12-05) for the handle storage and initializer frame |
| Supersedes | N/A |

## Purpose

The CloverVM C API exposes `clover_handle` as an opaque machine word. The VM
represents it as the address of a rooted `Value` slot. A moving collector can
rewrite the slot while native code continues to hold the same handle.

This design covers handles valid for one active native API call. Persistent
native roots are separate work.

## Public Contract

The public representation remains opaque and pointer-sized:

```c
typedef uintptr_t clover_handle;
```

Native extensions must not inspect or dereference the representation, compare
handles as object identity, or retain them after the active API call.

Every supported C API call receives a valid `clover_context *` for the active
native frame. Null, stale, or fabricated contexts are outside the API contract;
the handle implementation does not need to manufacture an error handle without
a valid context.

## Internal Handle Operations

The representation operations are small inline functions in the internal
`api/extension_handle.h` header. C API implementation files and extension-call
thunks use this header; it is not installed as part of the public extension
API.

The implementation distinguishes an existing rooted slot from a value that
needs a new root:

```cpp
clover_handle handle_from_rooted_slot(clover_context *ctx, Value *slot);
clover_handle allocate_handle(clover_context *ctx, Value value);

[[nodiscard]] Value resolve_handle(clover_handle handle);
```

`handle_from_rooted_slot` returns the address of an existing rooted slot.
Managed arguments already occupy stable `Value` slots in the native thunk
frame.

`allocate_handle` claims a rooted slot for a value produced by a C API call
and writes the value before calling the overflow helper. Filling the last
allocatable cell eagerly prepares the next overflow chunk, even if the
native call creates no further handles.

Only that eager chunk transition needs an out-of-line helper:

```cpp
namespace native_handle_detail
{
    void advance_handle_chunk_slow(clover_context *ctx);
}
```

The allocation helper is infallible at the Python level. Heap allocation can
request reclamation at a subsequent poll. `resolve_handle` dereferences the
opaque slot pointer.

## Managed Frame Storage

An extension thunk's builder reserves `frame_handle_cell_count` ordinary
temporary-register cells in its recorded frame size. Each invocation enters
with a fixed API-handle chunk on the Clover stack. Incoming argument handles
point to their own parameter slots.

The implementation uses a scoped `CodeObjectBuilder::TemporaryReg` while
emitting the extension call to record those cells in the frame layout.

The final cell is not available for handle allocation. It is a managed link to
the first overflow chunk:

```text
managed native thunk frame
  existing argument slots
    handle(argN) -> &argument_slot[N]
  fixed API-handle chunk
    [handle]
    [handle]
    ...
    [next HandleChunk or not_present]
```

All unused API-handle cells and the initial link cell contain
`Value::not_present()`.

## Overflow Handle Chunks

When the fixed frame chunk fills, allocation continues in a `HandleChunk` heap
object. Every chunk uses the same layout convention: all cells except the final
one are handle storage, and the final cell links to the next chunk.

```cpp
class HandleChunk final : public HeapObject
{
public:
    static constexpr size_t CellCount = 32;

    Value slots[CellCount];
};
```

All cells are initialized to `Value::not_present()`. There is no `used` count.
The context's allocation pointers identify the occupied prefix of the current
chunk, while every earlier chunk is known to be full because a successor is
allocated only after its predecessor fills.

`HandleChunk` is a managed, precisely scannable heap layout. Its descriptor
visits and updates every slot, including the final next-chunk cell. Unused cells
contain `not_present`, occupied cells contain API values, and the final cell
contains the next `HandleChunk` or `not_present`.

The raw `Value` span follows the existing `SlotObject` pattern rather than using
`Member<Value>` for each cell. `HandleChunk` supplies the corresponding native
layout metadata and manages ownership manually. Its release descriptor releases
every cell, including the next-chunk link.

While deferred refcounting remains, storing into an overflow `HandleChunk` cell
must incref the stored value. Storing into fixed managed-frame handle storage
must not incref: those cells use the same stack-root semantics as ordinary
managed frame slots. Reclaiming a `HandleChunk` releases its retained values.
This distinction disappears if tracing GC later replaces refcount ownership.

The chunk itself must use stable, non-moving storage. Indirect handles are
interior `Value *` pointers into the chunk, so moving a `HandleChunk` would
invalidate them even though the collector can update the values stored inside
it.

The frame link roots the first overflow chunk. Each chunk's final cell roots its
successor. The context does not separately own or remember any `HandleChunk`:

```text
managed frame link
  -> HandleChunk
       handle slots
       final link
         -> HandleChunk
              ...
```

When the managed native frame is unwound, its link cell ceases to be a stack
root. The first zero-refcount chunk then becomes reclaimable, and releasing that
chunk's retained cells makes the rest of the chain reclaimable through ordinary
managed ownership.

## Context And Allocation

The context uses the same allocation pointers for fixed frame storage and
overflow storage:

```cpp
struct clover_context
{
    ThreadState *thread;
    Value *handle_chunk_next;
    Value *handle_chunk_end;
    // Only selects deferred-refcount store ownership. Remove with refcounting.
    bool handle_chunk_is_overflow;
};
```

The interval `[handle_chunk_next, handle_chunk_end)` is available handle
storage. `handle_chunk_end` points at the reserved final link cell rather than
one past the complete chunk.

At an ordinary extension-thunk entry, the pointers select the fixed chunk in the
managed frame:

```cpp
ctx.handle_chunk_next = frame_handle_chunk_begin(fp);
ctx.handle_chunk_end = frame_handle_chunk_link(fp);
ctx.handle_chunk_is_overflow = false;
```

Allocation is a bump in the common case. The boolean selects the current
refcount store policy without requiring the context to remember a chunk object.
After the last allocatable cell is filled and rooted, the slow path allocates a
new stable `HandleChunk`, publishes it through the old link cell, and redirects
the same two context pointers to that chunk:

```cpp
void advance_handle_chunk_slow(clover_context *ctx)
{
    assert(ctx->handle_chunk_next == ctx->handle_chunk_end);

    HandleChunk *chunk = allocate_stable_handle_chunk();
    Value chunk_value = Value::from_oop(chunk);
    if(ctx->handle_chunk_is_overflow)
    {
        incref(chunk_value);
    }
    *ctx->handle_chunk_end = chunk_value;

    ctx->handle_chunk_next = &chunk->slots[0];
    ctx->handle_chunk_end =
        &chunk->slots[HandleChunk::CellCount - 1];
    ctx->handle_chunk_is_overflow = true;
}
```

Publishing the new chunk through the old link must follow normal managed-store
ownership rules. A frame link uses stack-root semantics; a link in an existing
`HandleChunk` retains its successor. The API value that caused the transition
was stored before this helper runs, so it remains rooted if allocation reaches a
safepoint.

## Scanning And Updating

Argument slots remain ordinary managed-frame roots. The fixed API-handle chunk
is part of the same managed frame and is scanned as mutable `Value` storage.
Following its final link reaches every overflow chunk, whose layout descriptor
scans and updates all of its slots.

Every safepoint record published while the native call is active must use frame
boundaries that include the complete fixed API-handle chunk, including unused
`not_present` cells and its final overflow-link cell. This remains true during
nested native-to-managed calls: the outer native frame and its entire fixed
handle region stay in the published managed frame chain until the outer call
returns.

The collector therefore reaches all indirect handle slots without scanning the
native C stack or treating `clover_context` as an independent root owner.

The context's `handle_chunk_next` and `handle_chunk_end` are allocation cursors,
not managed roots. They point into the stable Clover stack or stable
`HandleChunk` storage and do not need relocation updates.

## Native Module Initialization

The native module loader creates a frame from a shared, layout-only
`CodeObject` before calling the C initializer. The loader initializes the
module parameter and handle cells, then publishes the initializer FP and code
object for reclamation and nested frame placement. It constructs
`clover_context` from those handle cells. When the initializer returns, the
loader republishes the enclosing frame from the initializer's caller link and
restores the previous safepoint record. See [Native/Managed Boundary
Contracts](native-managed-boundaries.md#native-module-initializer-frame).

## Resolution

`resolve_handle` interprets the opaque machine word as a `Value *` and reads
that slot. A live handle can point to any of these slots.

- an argument slot in the active managed native frame;
- an occupied slot in the fixed frame API-handle chunk;
- an occupied slot in a live overflow `HandleChunk`.

The final link cell of any chunk, unused capacity, a foreign context, an expired
context, and arbitrary addresses are extension misuse. The public contract does
not require the VM to detect such misuse before dereferencing the handle.

The context does not retain `fp` or frame-derived validation metadata. Valid
handles may originate in an ordinary thunk frame, a module initializer frame,
or an overflow chunk.

The native callback's returned handle must be resolved before its managed frame
is unwound. An extension may return an incoming argument handle, a fixed-frame
API handle, or an overflow handle.

## Verification

The native-module checks cover the public C ABI and result and exception
behavior. Handle tests should cover:

- argument handles aliasing their original managed argument slots;
- API results using fixed frame storage;
- transition to one and multiple overflow chunks;
- returning argument, fixed-frame, and overflow handles;
- scanning and updating values in every storage class;
- frame-versus-overflow retain and release behavior under deferred refcounting;
- cleanup after normal and exceptional native returns;
- nested native-to-managed calls while the outer handle frame remains live.
