# CloverVM Function Calling Convention

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Managed frame layout, callee-owned parameters, entry, return, and interpreter dispatch state |
| Owning layers | `CodeObject` owns frame metadata. Codegen owns caller argument sources. The interpreter owns managed entry and return. Native boundaries and the JIT consume the contract. |
| Validated against | Single-stack runtime at `1f3fba7b` and AArch64 recovery at `8475550f` (2027-01-01) |
| Supersedes | The overlapping frame placement and parameter-slot reuse in the [previous contract](https://github.com/runehol/clovervm/blob/5a0470ef/doc/function-calling-convention.md#call-argument-windows) |

The [single-stack design](single-stack-interpreter.md) gives the assembly
walkthrough and the planned extensions for compiled calls.

This document defines CloverVM's managed frame and call conventions. It focuses
on the layout and transition rules shared by the interpreter, runtime-generated
thunks, native boundary adapters, and compiled managed code. Opcode
inventories, copied implementation snippets, and helper signatures are not part
of the contract.

The [callee-owned frame convention](callee-owned-frame-convention.md) details
frame placement, operator continuations, and compiled entry.

CloverVM uses register/accumulator bytecode over managed frame slots:

- parameters, locals, temporaries, and caller argument sources live in managed
  frame slots;
- most expression results and every ordinary return value travel through the
  accumulator;
- the frame pointer identifies the current managed frame;
- interpreted, compiled and native code share the machine stack.

See [Native/Managed Boundary Contracts](native-managed-boundaries.md)
for re-entry and root publication.

## Logical Registers

A bytecode register is a signed FP-relative offset in units of `Value`.
Parameter `i` is at `2 + i`, local `j` at `-5 - j` and temporary `k` at
`-5 - n_locals - k`. Explicit register ranges contain only temporaries
and descend in address order. The [register convention](single-stack-interpreter.md#bytecode-registers-are-frame-offsets)
also defines the disassembly names and excludes header and padding slots.

## Frame Header

FP points to the previous native FP. The machine return address is at
`fp[1]`. Every interpreted activation owns four more words below FP.

| Offset | Contents |
|---|---|
| −1 | Saved bytecode continuation for this activation |
| −2 | Tagged code object for this activation |
| −3 | Operator continuation kind or retry index |
| −4 | Saved operand |

The [frame diagram](single-stack-interpreter.md#frame-layout-and-dispatch)
compares this layout with framed compiled code. A frameless compiled leaf
can omit the machine record.

## Call Argument Windows

Argument-base operands identify caller source registers. Expanded arguments
can arrive in tuple and dict transport, and implicit calls can supply
individual values. The callee's padded parameter extent starts immediately
below the caller's fixed extent.

Before entry, the binder writes the final values into the callee's canonical
parameter slots. Depending on the call shape, the managed adaptation path may:

- validate arity;
- copy default values;
- bind explicit keyword values;
- construct callee `*args` or `**kwargs` values;
- insert a bound receiver;
- reject duplicates or missing required arguments.

Those are Python call semantics owned by
[Function Call Adaptation](function-call-adaptation.md). The calling convention
only requires that the resulting parameter slots match the selected target
`CodeObject` before entry.

## Function Entry

Once resolution selects the function, the caller reserves its aligned
parameter area, including space for defaults and any receiver. Binding
writes parameter zero at the lowest address and subsequent parameters
at increasing addresses. A zero-argument reservation consumes no bytes.
Neither reservation nor binding services a safepoint.

The shared call stub dispatches through the code object's executable entry.

- Interpreted entry adopts the vector. The callee saves FP and the machine
  continuation, establishes its bytecode state and allocates the rest of
  its frame. `Enter` clears locals, temporaries and continuation slots,
  handles [tiering](single-stack-interpreter.md#tiering-in-enter) and polls.
- AArch64 compiled entry loads up to eight bound parameters into registers
  and leaves further arguments on the stack. The function travels in `x20`.
  A side exit reconstructs the interpreted frame before the interpreter resumes.

The caller owns argument cleanup on both architectures. A pending
safepoint request does not change the selected tier.

### Method Calls

Direct method-call lowering keeps the optional receiver and explicit
arguments live in the caller. Method lookup decides whether the binder supplies
`self`. The callee receives the same parameter layout as an ordinary call.

Receiver binding belongs to guarded method lookup and call adaptation. It is
not encoded as a different callee frame layout.

### Internal Code-Object Entry

Generated thunks use [`CallPrepared`](single-stack-interpreter.md#prepared-calls)
when they already hold a function and one argument per parameter. The
fixed binder copies the prepared values without repeating lookup or
Python argument adaptation. Native code-object entry creates a function
and uses the ordinary native entry adapter.

### Native function entries

The [native function factory](../src/object_model/native_function.cpp)
creates a collectible `Function` with a stable, collectible `CodeObject`.
The function traces its code object. The code object stores the binding
signature, native target and entry addresses. It has no bytecode or
source offsets. Explicit JIT compilation returns `NoBytecode`.

Binding still applies defaults and keyword remapping before dispatch.
The factory selects a linked entry for the bound arity (zero through
seven). Both interpreter ports use the bound argument vector. Compiled
AArch64 callers use [dedicated register entries](aarch64-jit-calling-convention.md#cross-engine-calls).

Intrinsics receive the thread and borrowed values. Extensions receive a
context and [handles to writable cells](indirect-native-handles.md#managed-frame-storage).
An adapter resolves its result and enters the exception search at its
own frame if it receives a marker. Internal bytecode bodies such as
dictionary helpers can still embed `CallIntrinsicN`.

## Return

A returning callee restores the incoming machine link. The result travels
in `x0` on AArch64 or `rax` on x86-64. The interpreter resume stub moves
it to the accumulator, restores SP from the caller's own extent and
installs the interpreter marker. The C++ handler loads the saved bytecode
PC and active dispatch table and polls before dispatch. This works whether
the callee kept its parameter vector or released it on compiled entry.

A failed call follows the [exception search](single-stack-interpreter.md#interpreted-catch-transfer).
When C++ calls Python, the native-to-managed entry adapter returns the
exception marker to C++ with the exception pending.

## Threaded Interpreter State

The [six-argument handler signature](single-stack-interpreter.md#interpreter-call-convention)
carries the accumulator, FP, bytecode PC, dispatch table, code object
and thread. A `musttail` transfer releases any temporary C++ frame before
the next handler or assembly stub runs. The caller saves its bytecode
continuation in its own frame before transferring control to the callee.

## Stack Ownership And Root Visibility

The [frame walker](../src/memory/managed_frame_roots.h) visits each
interpreted frame's parameters, locals, temporaries, saved operand and
code object. It skips padding and raw metadata. Native code registers
its own roots. The thread publishes a walk only during safepoint service.

## Required Invariants

- Caller source registers remain live until binding has consumed them.
  The outgoing area is disjoint from the caller's fixed frame.
- The caller saves its own bytecode continuation. A callee needs only
  the machine return address to select the right continuation.
- Every collecting path preserves a walkable chain and exposes live roots.
  Padding and untagged frame metadata are excluded from the scan.
- Frame layout changes must agree across bytecode generation, interpreter
  dispatch, JIT lowering, recovery, exception handling and collection.

## Related Documents

- [Function Call Adaptation](function-call-adaptation.md) owns Python signature
  binding, defaults, keyword calls, `*args`, and `**kwargs` policy.
- [Native/Managed Boundary Contracts](native-managed-boundaries.md) owns
  boundary activations, stack-walk publication, and native result
  conventions.
- [Exception Transport And Protocols](exception-transport-and-protocols.md) owns
  managed unwinding and exception-marker adaptation.
- [Tracing and safepoints](architecture.md#tracing-and-safepoints) describes
  root discovery and object lifetime.
- [JIT Compiler and IR](jit-compiler-and-ir.md) owns compiled entry, return, and
  deoptimization requirements built on this frame contract.
- [AArch64 JIT Calling Convention](aarch64-jit-calling-convention.md) defines
  the register and transition contract for compiled managed code.
