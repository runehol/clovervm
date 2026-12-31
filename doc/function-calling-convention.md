# CloverVM Function Calling Convention

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Managed frame layout, callee-owned parameters, entry, return, and interpreter dispatch state |
| Owning layers | `CodeObject` owns frame metadata. Codegen owns caller argument sources. The interpreter owns managed entry and return. Native boundaries and the JIT consume the contract. |
| Validated against | `f97258db` (2026-12-04) |
| Supersedes | The overlapping frame placement and parameter-slot reuse in the [previous contract](https://github.com/runehol/clovervm/blob/5a0470ef/doc/function-calling-convention.md#call-argument-windows) |

For the updated frame offsets and return convention, see the
[Stage 2 layout](single-stack-interpreter.md#frame-layout-and-dispatch).
The frame diagrams below predate that migration.

This document defines CloverVM's managed frame and call conventions. It focuses
on the layout and transition rules shared by the interpreter, runtime-generated
thunks, native boundary adapters, and compiled managed code. Opcode
inventories, copied implementation snippets, and helper signatures are not part
of the contract.

The [callee-owned frame convention](callee-owned-frame-convention.md) details
frame placement, operator continuations, and bounded compiled entry.

CloverVM uses register/accumulator bytecode over managed frame slots:

- parameters, locals, temporaries, and caller argument sources live in managed
  frame slots;
- most expression results and every ordinary return value travel through the
  accumulator;
- the frame pointer identifies the current managed frame;
- the current hand-written interpreter and native runtime execute on the native
  machine stack while accessing the separate Clover stack explicitly.

The Clover stack is not a C or C++ ABI stack. During JIT bring-up, generated
Python code retains the native architectural stack and addresses Clover storage
through a fixed managed-frame register. On AArch64 that register is `x21`;
`sp` and `x29` retain their platform ABI meanings. Arbitrary native frames and
managed values therefore remain on their respective stacks without a stack
switch. Native/managed transition rules are defined separately in
[Native/Managed Boundary Contracts](native-managed-boundaries.md).

## Logical Registers

Each `CodeObject` describes three logical slot groups:

- parameters, printed as `p0`, `p1`, ...;
- locals and temporaries, printed as `r0`, `r1`, ...;
- a fixed frame header around the frame pointer.

Parameters occupy positive offsets from the frame pointer. Locals and
temporaries occupy negative offsets and grow downward as their logical register
number increases.

Physical parameter storage is padded to the native ABI alignment. With the
current 8-byte `Value` and 16-byte alignment, an odd parameter count reserves
one padding slot. Its contents are unspecified. Binding, introspection and
GC use the logical count and skip this slot.

## Frame Header

The current managed frame header occupies four slots at and above the frame
pointer:

```text
fp[3]  interpreter return program counter
fp[2]  interpreter return code object
fp[1]  compiled-code return program counter
fp[0]  previous managed frame pointer
```

The slots have distinct roles:

- `fp[0]` links the active managed frame chain;
- `fp[2]` and `fp[3]` restore interpreter execution after an interpreted
  callee returns;
- `fp[1]` holds an executable compiled return continuation. The active call
  carries the active native return address in the hardware link register.
  Interpreter entry initializes the header slot to `not_present`. Non-leaf
  compiled code uses it to preserve its incoming link register.

Frame payload pointers stored in header slots use the runtime's documented
frame-payload encoding. Code that scans ordinary managed `Value` slots must not
mistake header payloads or padding for Python object references.

The conceptual layout is:

```text
higher addresses

    p0
    p1
    ...
    final parameter
    optional ABI padding
    interpreter return pc       fp[3]
    interpreter return code     fp[2]
    compiled return pc          fp[1]
fp  previous frame pointer      fp[0]
    r0                          fp[-1]
    r1                          fp[-2]
    ...

lower addresses
```

Frame construction, stack scanning, unwinding, native entry, and compiled code
must agree on this layout. Changing it is a cross-layer architecture
change, not a local opcode refactor.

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

Ordinary Python-visible calls enter through a `Function`. The `Function` entry
path owns target selection and call adaptation; a call site must not select an
arbitrary code object and bypass those semantics.

After adaptation, frame entry:

1. Derive the callee frame pointer from the caller's fixed low address and
   the target's padded parameter count.
2. Leave argument padding untouched. Save the continuation PC in the
   caller and initialize the callee's header around the bound vector.
3. Dispatch to `Enter #n_slots` or to the eligible published AArch64 entry
   thunk. The compiled path uses the same callee frame and binding.

`Enter` has an unsigned little-endian 16-bit operand counting actual slots,
including alignment padding. The count is always even and covers the padded
locals, temporaries, and optional two continuation slots below FP.
The builder reserves `Enter #0` before emitting the body and patches its operand
in place during finalization. The interpreter clears pairs of slots to
`not_present` with AArch64 `stp`; zero slots is valid. This replaces selective
analysis-driven entry `ClearLocal` instructions and class-entry local clearing.
Semantic clears and checked deletion remain in the body. Resumes into an existing
frame skip `Enter`.

After clearing, interpreted `Enter` checks for a pending safepoint, including
when the clear count is zero. It publishes the initialized frame and live
accumulator with the resume PC after `Enter`. A pending safepoint uses this
path even if an otherwise eligible compiled body is published. Compiled
execution represents uninitialized logical slots in its entry state. Side
exits restore that state and initialize below-FP padding and continuations before
interpreter re-entry can poll.

### Method Calls

Direct method-call lowering keeps the optional receiver and explicit
arguments live in the caller. Method lookup decides whether the binder supplies
`self`. The callee receives the same parameter layout as an ordinary call.

Receiver binding belongs to guarded method lookup and call adaptation. It is
not encoded as a different callee frame layout.

### Internal Code-Object Entry

VM-generated thunks sometimes enter an already-selected `CodeObject`. That is a
narrow internal operation with these preconditions:

- the thunk has selected the correct code object;
- the complete source argument list has already been prepared in parameter order;
- no public callable lookup or argument binding remains to perform.

Internal code-object entry copies the prepared arguments into callee-owned
slots and uses the ordinary return layout.
Class bodies, module startup, protocol adapters, and constructor thunks may have
different target-selection policy while still sharing the managed frame
contract.

### Native Function Thunks

Python-visible native implementations are represented through managed
`Function` entry. Their thunk frames receive parameters through the same `p`
slots, then cross to native execution through the native/managed boundary.

The number of intrinsic helper variants and their concrete bytecodes are not
part of this calling convention. Adding a helper arity does not change the
managed frame contract.

## Return

An ordinary managed return carries its result in the accumulator. It restores:

- the previous frame pointer from `fp[0]`;
- the caller's interpreter code object from `fp[2]`;
- the caller's interpreter program counter from `fp[3]`.

Generated managed returns restore the previous managed frame pointer from
`fp[0]` and return through the active hardware link register. The durable
continuation in `fp[1]` supports paths that must reconstruct that link state.
Native boundary returns additionally restore the thread's published Clover
frame frontier as described in the boundary document.

JIT IR represents this distinction explicitly. `Return` consumes the result,
previous frame pointer, return code object, and return PC, then performs the
managed frame restoration above. `BareReturn` carries only a result and
performs no managed-frame restoration; it is used by code whose surrounding
ABI already owns that state.

Exception propagation may leave a frame through unwind machinery rather than
ordinary return, but it must preserve the same frame-chain and caller-state
invariants. `Value::exception_marker()` is a boundary/protocol result, not an
ordinary Python return value.

## Threaded Interpreter State

The threaded interpreter carries its hot execution state through a fixed native
handler signature:

- current managed frame pointer;
- bytecode program counter;
- accumulator;
- dispatch table;
- current code object.

Handler-to-handler dispatch uses `musttail`. The fixed signature and frameless
hot handlers are performance constraints: they allow the compiler to keep
interpreter state in stable native registers across dispatch. Adding persistent
interpreter state to that signature or introducing native frames in hot handlers
requires measurement and frame-shape verification.

Only the managed frame pointer belongs to the Clover frame chain. The other
interpreter values are live execution state and must be published explicitly
when a safepoint or native transition requires them to become durable roots or
resume metadata.

## Stack Ownership And Root Visibility

The current hand-written interpreter uses a separate Clover stack containing
only VM-controlled managed state:

- frame headers;
- parameters;
- locals and temporaries;
- caller argument sources and interpreter continuation state.

The initial JIT preserves this split without changing the architectural stack
pointer. Generated Python code addresses managed frame state through a
fixed managed-frame register while `sp` and the platform
frame pointer continue to describe the native activation. The compiled-return
header slot remains the durable managed continuation while the hardware link
register carries the active call and return.

At safepoints and native re-entry boundaries, the runtime publishes the
managed frontier and all required roots. Native adapters install and restore
the fixed thread and managed-frame
registers around generated execution; they do not switch stacks. Nested
re-entry links a new managed activation to the published frontier while nesting
normally on the native stack.

The [managed frame walker](../src/memory/managed_frame_roots.h) visits
each frame's logical parameters, locals, temporaries, saved operand and
code object. It skips padding and raw frame metadata. The host stack
stays outside that scan.

A later generated interpreter and mixed-stack walker may move managed Python
frames onto the ordinary platform stack. That migration requires exact frame
classification across managed and native regions and is not part of the initial
calling convention used to bring up the JIT.

## Required Invariants

- Parameters live above the frame pointer; locals and temporaries live below
  it.
- Physical parameter storage is ABI-aligned without changing the logical
  Python signature.
- The caller's fixed extent and the callee's padded parameter count determine
  the new FP. The caller and callee extents are disjoint.
- Call adaptation reads caller-owned sources and writes callee-owned parameters.
- Every managed frame links to the previous frame through the fixed header.
- Interpreter return state and compiled return state remain distinct.
- Ordinary return values travel in the accumulator.
- Public calls use `Function` entry semantics; direct code-object entry is an
  internal pre-adapted operation.
- Method receiver binding changes argument contents, not frame layout.
- During JIT bring-up, generated code, C, C++, extensions, and the hand-written
  interpreter retain the native architectural stack, which remains opaque to
  managed root scanning; transition or handle records publish every managed
  value needed across a native boundary.
- Generated managed code addresses durable frame state through the fixed
  managed-frame register and never places managed values, spills, or outgoing
  managed call windows on the native stack.
- The frame walker skips alignment padding. Raw frame payloads use the
  prescribed encoding.
- Changes to header layout, register encoding, alignment, or entry/return shape
  are coordinated across codegen, interpreter, JIT lowering, unwinding,
  safepoints, native boundaries, and tests.

## Related Documents

- [Function Call Adaptation](function-call-adaptation.md) owns Python signature
  binding, defaults, keyword calls, `*args`, and `**kwargs` policy.
- [Native/Managed Boundary Contracts](native-managed-boundaries.md) owns
  boundary activations, frame-frontier publication, and native result
  conventions.
- [Exception Transport And Protocols](exception-transport-and-protocols.md) owns
  managed unwinding and exception-marker adaptation.
- [Tracing and safepoints](architecture.md#tracing-and-safepoints) describes
  root discovery and object lifetime.
- [JIT Compiler and IR](jit-compiler-and-ir.md) owns compiled entry, return, and
  deoptimization requirements built on this frame contract.
- [AArch64 JIT Calling Convention](aarch64-jit-calling-convention.md) defines
  the register and transition contract for compiled managed code.
