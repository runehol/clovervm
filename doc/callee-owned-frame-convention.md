# Callee-Owned Frames and Calling Convention

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Disjoint interpreter frames, callee-owned parameters, root publication, and bounded AArch64 interpreter-to-JIT entry |
| Owning layers | Codegen keeps caller operands live. Call adaptation binds parameters. The interpreter owns managed frame entry and exit. The JIT owns compiled transport and recovery. |
| Validated against | `f97258db` (2026-12-04) |
| Supersedes | The overlapping frame placement and parameter-slot reuse in the [previous managed calling convention](https://github.com/runehol/clovervm/blob/5a0470ef/doc/function-calling-convention.md#call-argument-windows) |

This document explains callee ownership in the current [managed calling
convention](function-calling-convention.md). The frame-aware GC walker and
general compiled calls remain follow-up work.

## Interpreter Frame Layout

The managed stack grows toward lower addresses. A callee occupies a disjoint
allocation immediately below the caller's fixed frame extent. Keep the existing
frame-pointer offsets, descending parameter order, and 16-byte alignment.

```text
Higher addresses
  Caller parameters, header, locals, and temporaries
  Caller alignment padding if needed
  Caller continuation metadata and saved value, where needed
  ── caller low address = callee high address (exclusive) ──
  Callee p0
  Callee p1
  …
  Last callee parameter
  Parameter padding if needed
  fp[3]   caller bytecode continuation
  fp[2]   tagged caller CodeObject
  fp[1]   compiled return continuation
  fp[0]   previous managed frame pointer
  fp[-1]  callee local or temporary 0
  …       remaining locals and temporaries
  Alignment padding if needed
  Callee continuation metadata, where needed  [callee_low + 1]
  Callee saved value, where needed             [callee_low]
Lower addresses ↓
```

Let `P` be the callee's padded parameter count and `L` its padded extent below
FP, including the two continuation slots when present. Distances are in
eight-byte slots.

```text
callee_fp  = caller_low - (P + 4)
callee_low = callee_fp - L
allocation = [callee_low, caller_low)
```

The caller's argument-base operands identify source values. The caller's fixed
extent and the callee's layout determine the new frame address. For example,
in `f("a", B() + B())`, the first argument to `f` remains in a caller temporary
while the operator method executes below the caller's frame.

## Call, Enter, and Return

The no-safepoint interval applies to each transfer into an interpreted
callee. A call, attribute load, or operator instruction can invoke multiple
functions while completing one operation. For each invocation, the interval
starts when that invocation's target has been selected and ends when its
`Enter` finishes initialization. Each invoked function can reach safepoints
after entry, even while the original instruction is still in progress.

1. **Resolve the target.** Target resolution may execute Python while the
   caller is still the active frame. Expanded-call bytecodes materialize the
   positional tuple and exact-string keyword transport before binding.
2. **Prepare the binding.** Once the target is resolved, a successful
   interpreted call runs without a safepoint until `Enter` finishes clearing
   the callee's slots. Validate the binding and build or reuse the tuple bound
   to `*args` and the dict bound to `**kwargs` before writing the callee frame.
   Preparation may allocate these objects and request a safepoint. `Enter`
   services that request after clearing. Binding failures abandon entry and
   propagate at the caller's callsite.
3. **Commit and enter.** Use the fixed callee extent and bind each parameter
   directly to its destination. This includes a receiver prefix, reordered
   keyword values, defaults, and prepared collector references. The binding
   plan describes the mapping and requires no intermediate array of bound
   values. Initialize the frame header and dispatch to interpreted `Enter`
   unless the target qualifies for compiled entry below. The commit runs without
   allocation, Python callbacks, or a safepoint. `Enter` sets locals,
   temporaries, and both continuation slots when present to
   `Value::not_present()`, then polls. If a safepoint is requested, publish
   the complete frame and live entry accumulator with the resume PC after
   `Enter`. This includes frames with no slots to clear. The threaded
   interpreter needs no additional persistent dispatch argument.

   The call instruction leaves the interpreted entry poll to `Enter`.
   Compiled entry and recovery use the publication rules below.
4. **Return or unwind.** Restore the caller from the saved continuation and
   pop the callee as a unit. A normal return carries the result in the
   accumulator. An exception first looks for a handler at the raising
   instruction, then uses each saved continuation to locate the caller's
   callsite as it unwinds. Native re-entry links suspended caller frames
   into the chain used for root scanning.

## Operator Continuations

Each active interpreter frame needs at most one operator continuation. While a
method runs, the caller is suspended. An operator invoked by that method uses
its own active frame, including during recursion. The method's arguments
are bound into the callee. The caller owns the continuation state. Its slots
stay valid and scannable after the operation finishes or is abandoned. Any
saved value remains rooted until a later continuation overwrites it or the
frame exits.

Functions that can suspend for an operator retry or truthiness completion
reserve two fixed slots at the bottom of the frame, below the padded ordinary
locals and temporaries. The lowest slot holds a saved `Value`. The next slot
holds continuation metadata as a tagged SMI. The operator and its
continuation locate both slots from the fixed frame extent, with no per-opcode
slot operand. `Enter` clears both to `Value::not_present()`.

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

The interpreted layout fixes the kind of each slot independently of call
history. If one branch calls a function and another skips it, every caller
slot has the same classification at the join. On the calling path, the
callee's parameters and header occupied storage below the caller and were
popped on return or unwind.

Reclamation follows the published frame chain, including suspended callers
and native handle frames during re-entry. The walker visits the frame's tagged
slots and the header's tagged caller-code reference. The collector also visits
the active code and accumulator from the publication and the other registered
roots, including the pending exception. Raw links, continuation addresses, and
padding are skipped. The layout determines which cells to visit independently
of the PC. Initialized slots can retain dead tagged values until they are
cleared, reused, or popped.

## Compiled Entry and Recovery

The AArch64 interpreter can enter an already-published compiled body with at
most eight logical parameters. With `CLOVERVM_ENABLE_JIT`, the call that
exhausts the tiering budget attempts synchronous compilation. Both explicit
and automatic publication use the same entry checks. A pending safepoint
or insufficient room for spills selects interpreted `Enter`. The interpreter
binds into the same callee-owned slots in either case. The arity thunk
loads register arguments from those slots.
Executable AArch64 JIT code objects validate their interpreter entry thunk at
construction.

A normal compiled return restores the caller from the frame header. A side
exit reconstructs the current callee in place. It clears below-FP padding and
continuation slots omitted from the snapshot before interpreter re-entry can
poll. A Python call reached in compiled code exits to the interpreter at the
call bytecode.

Spills start below the aligned locals and temporaries. Entry checks that
this extent plus the spill count fits between FP and the managed stack
limit. Spills can reuse the callee's continuation slots because the body
cannot call Python or safepoint before side exit. Return discards the
frame. Recovery consumes any live spills before clearing those slots.
Compiled loop backedges do not poll, so collection requests can be delayed
until return or side exit.

Stack-passed compiled arguments, compiled safepoints and direct JIT-to-JIT
calls remain follow-up work. Native and managed stacks remain separate.

See the [AArch64 JIT calling convention](aarch64-jit-calling-convention.md),
[native boundary contracts](native-managed-boundaries.md), and
[issue #131](https://github.com/runehol/clovervm/issues/131).
