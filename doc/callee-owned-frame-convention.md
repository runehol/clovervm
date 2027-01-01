# Callee-Owned Frames and Calling Convention

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Disjoint interpreter frames, callee-owned parameters, root publication, and AArch64 interpreter-to-JIT entry |
| Owning layers | Codegen keeps caller operands live. Call adaptation binds parameters. The interpreter owns managed frame entry and exit. The JIT owns compiled transport and recovery. |
| Validated against | Single-stack runtime at `1f3fba7b` and AArch64 recovery at `8475550f` (2027-01-01) |
| Supersedes | The overlapping frame placement and parameter-slot reuse in the [previous managed calling convention](https://github.com/runehol/clovervm/blob/5a0470ef/doc/function-calling-convention.md#call-argument-windows) |

The callee owns frame allocation. The caller owns outgoing argument
storage and restores its own SP on return. See the [calling convention](function-calling-convention.md)
for the shared rules across tiers.

## Interpreter Frame Layout

For a caller whose fixed frame ends at address `S`, let `P` be the
callee's padded parameter count in slots. The caller reserves `P` slots
below `S`. The interpreted callee adopts them and places its two-word
machine record immediately below them. All addresses below use `Value *`
arithmetic.

```text
argument_base = S - P
callee_fp     = argument_base - 2
callee_low    = callee_fp - interpreter_below_fp_slots
```

Parameter zero is at `callee_fp[2]`. Four interpreter-only slots precede
the first local at `callee_fp[-5]`. The [complete layout](single-stack-interpreter.md#frame-layout-and-dispatch)
includes the continuation pair and alignment padding.

## Call, Enter, and Return

The caller resolves the target, reserves the argument area and binds
into ascending slots. Before the machine call, the caller records its
own bytecode continuation. The callee installs its own code object and
an empty saved PC. `Enter` initializes the rest of the frame before polling.
The [return stub](single-stack-interpreter.md#4-return-through-the-saved-machine-address)
returns through the saved machine address. The interpreter resume stub
restores the caller's extent and the C++ handler resumes at the saved PC.

## Operator Continuations

Each active interpreter frame needs at most one operator continuation. While a
method runs, the caller is suspended. An operator invoked by that method uses
its own active frame, including during recursion. The method's arguments
are bound into the callee. The caller owns the continuation state. Its slots
stay valid and scannable after the operation finishes or is abandoned. Any
saved value remains rooted until a later continuation overwrites it or the
frame exits.

Every interpreted frame reserves two fixed slots. The metadata at
`fp[-3]` is a tagged SMI when active. The saved operand is at `fp[-4]`.
`Enter` initializes both to `Value::not_present()`.

The saved return PC points to the continuation. On `NotImplemented`,
`CheckOperatorNotImplemented` looks back three bytes for the binary operator
opcode, for both register and immediate forms.
`CheckTernaryOperatorNotImplemented` looks back four bytes. Each distance is
part of its bytecode format. An operator format with a different distance
requires a matching continuation variant.

The continuation derives the dispatch table from the original opcode and
decodes the register or immediate operands from that instruction. Operands
already in caller slots stay live there. Save the accumulator operand only
when the retry needs it, because Return replaces the accumulator with the
method result. Operator retry stores only the retry index in the metadata slot.
Packing the table ID into the same SMI would save the opcode-to-table lookup
while leaving the operand decode necessary. Further retries return to the
same continuation and update the same retry slot.

Truthiness completion reuses the same pair. The metadata slot holds the result
kind so the continuation validates the result according to `__bool__` or
`__len__`. For conditional jumps, the saved-value slot holds the original
receiver, which completion restores to the accumulator after deciding the
branch. Boolean conversion and negation only need the metadata slot. The
continuation opcode determines the meaning of the two slots.

## Root Publication

At a safepoint the thread publishes the live [native frame chain](native-managed-boundaries.md#frame-links-across-native-re-entry).
The interpreter roots its accumulator separately. The walker visits the
code object, saved operand and logical parameter, local and temporary slots.
The return address, saved PC and padding are outside the root set.

## Compiled Entry and Recovery

[Automatic tiering](single-stack-interpreter.md#tiering-in-enter) publishes
a successful compilation for subsequent calls. The [AArch64 entry adapter](aarch64-jit-calling-convention.md#entry-and-exit-thunks)
keeps the bound vector intact, loads up to eight register arguments and
copies any overflow below its frame record. A guard exit may shift FP.
The [transition
program](single-stack-interpreter.md#side-exits-with-different-frame-pointers)
reads spills relative to the destination FP while both frame extents are
protected. Normal return and side exit share the interpreter resume stub.

Compiled loop polls can collect with live stack arguments. AArch64
[direct and indirect managed calls](aarch64-jit-calling-convention.md#guarded-positional-calls)
use the same [stack argument layout](aarch64-jit-calling-convention.md#compiled-call-allocation-contract).
