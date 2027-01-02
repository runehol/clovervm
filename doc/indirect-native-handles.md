# Indirect Native Handles

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Call-scoped native handles, root publication, overflow storage, and relocation |
| Owning layers | Native extension API, managed frames, thread state, and memory management |
| Validated against | [Adapter assembly](../src/runtime/aarch64_interpreter.S), [x86-64 assembly](../src/runtime/x86_64_interpreter.S) and [initializer](../src/import_system/native_extension_loader.cpp) |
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

The assembly adapter passes the address of each writable argument cell as
a handle. C API implementations use these operations from the internal
[extension handle header](../src/api/extension_handle.h).

```cpp
clover_handle allocate_handle(clover_context *ctx, Value value);
Value resolve_handle(clover_handle handle);
[[nodiscard]] Borrowed<> borrow_handle(clover_handle handle);
```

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

The assembly adapter builds a fresh `clover_context` and eight handle
cells below its frame pointer. Offsets below are in `Value` slots.

| Slots | Contents | Scanned |
|---|---|---|
| −4 through −1 | Thread, next cell, end cell, current chunk | No |
| −12 through −6 | Seven local handles | Yes |
| −5 | Link to the first overflow chunk | Yes |

The adapter initializes all eight cells to `Value::not_present()`. Both
interpreter ports pass addresses into the caller's bound vector starting
at `fp[2]`. On x86-64, the sixth and seventh outgoing arguments are copies
of those addresses on the stack. Only the cells they point to are roots.

The [AArch64 JIT adapter](aarch64-jit-calling-convention.md#cross-engine-calls)
spills its `n` arguments into consecutive cells starting at `fp[-12-n]`
before installing the context pointer in `x0`. The spill cells remain
addressable until the adapter returns.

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

The chunk uses stable storage because handles point into its slot array.
The adapter's link cell roots the first chunk and each chunk's final cell
roots its successor. The context borrows the current chunk for allocation
and write barriers. Once the adapter returns or unwinds, the collector
can reclaim an unreachable chain.

## Context And Allocation

The context uses one cursor for frame and overflow storage:

```cpp
struct clover_context
{
    ThreadState *thread;
    Value *next;
    Value *end;
    HandleChunk *current_chunk = nullptr;
};
```

Allocation bumps `next` up to `end`, the reserved link cell. While
`current_chunk` is null, these writes go into frame roots. Once there is an
overflow chunk, the same store uses the pre-store barrier with that chunk as
the owner.

After the last payload cell is filled, the slow path allocates a stable
`HandleChunk` and publishes it through the frame link or the previous
chunk's final cell. The frame link is a root, and a heap link points to an
already-old chunk. The slow path then points `next` and `end` into the new
chunk and sets `current_chunk`. The value that caused rollover is rooted before
allocation.

## Scanning And Updating

The [reference map](jit-reference-map-lookup.md#two-sources-of-maps) for
the instruction immediately after the native call selects every argument
cell and all eight handle cells. It excludes the context, saved frame
record and padding. During a callback the stack walker reaches the
suspended adapter through the [native frame chain](native-managed-boundaries.md#frame-links-across-native-re-entry).
The collector rewrites the selected cells in place and follows the link
to scan the overflow chain. Handle addresses stay valid throughout.

## Native Module Initialization

The [loader](../src/import_system/native_extension_loader.cpp) calls the
initializer directly. It registers two writable slots as borrowed roots,
one for the module and one for the handle chain head. It initializes
`next` and `end` to the head and calls `advance_handle_chunk_slow` once
before invoking the initializer. The first handle thus lives in a stable
chunk. Both registrations end when the initializer returns. See
[Native/Managed Boundaries](native-managed-boundaries.md#native-module-initializer-frame).

## Resolution

`resolve_handle` reads the current value. [`borrow_handle`](native-rooting-policies.md#borrowing-a-c-api-handle)
returns a view of the same slot without registering another root. Reload
through the view after managed re-entry and discard it before the native
call returns. A live handle can point to any of these slots.

- An argument cell in the bound vector or JIT spill area.
- An occupied local handle cell in the adapter.
- An occupied cell in a live `HandleChunk`, including an initializer's chain.

The final link cell of any chunk, unused capacity, a foreign context, an expired
context, and arbitrary addresses are extension misuse. The public contract does
not require the VM to detect such misuse before dereferencing the handle.

The adapter dereferences the returned handle while the frame is intact.
The resulting `Value` can be an ordinary result or an exception marker.
Both cases must work for argument, local and overflow handles.

## Verification

[Interpreter tests](../tests/test_interpreter.cpp) exercise all arities
and wide calls through collection and exceptions. [Native module tests](../tests/test_native_module_build.cpp)
check initializer re-entry and writable handle repair. [AArch64 execution tests](../tests/test_aarch64_execution.cpp)
also check the return PC selected by compiled callers. Together these
tests cover argument aliases, local handles, multiple overflow chunks,
returning handles from each storage class, root repair during re-entry,
reclamation after unwinding and nested calls while the outer handle frame
remains live.
