# Callee-Owned Frames and Calling Convention

| Field | Value |
|---|---|
| Document type | Design |
| Status | Draft |
| Implementation | Proposed |
| Scope | Disjoint managed frames, direct argument binding, and frame publication |
| Owning layers | Codegen keeps caller operands live. Call adaptation binds parameters. The interpreter owns managed frame entry and exit. The JIT owns compiled transport and recovery. |

The existing [managed calling convention](function-calling-convention.md)
describes the implementation. This draft records the proposed replacement.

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

1. **Prepare.** Resolve the target, validate the binding, and prepare any
   required collectors. Expanded-call bytecodes materialize the positional
   tuple and exact-string keyword transport before binding. Build or reuse the
   tuple bound to `*args` and the dict bound to `**kwargs` before committing.
   The caller remains active and owns the argument roots. Any receiver,
   resolved target, or prepared value held outside that frame needs a root
   wherever preparation can re-enter or reach a safepoint. Binding failures
   propagate at the caller's callsite.
2. **Commit and enter.** Reserve the callee extent and bind each parameter
   directly to its destination. This includes a receiver prefix, reordered
   keyword values, defaults, and prepared collector references. The binding
   plan describes the mapping and requires no intermediate array of bound
   values. Initialize the frame header and run the fresh-entry `Enter` clear
   before publishing the frame. `Enter` sets locals, temporaries, and both
   continuation slots when present to `Value::not_present()`. The commit runs
   without allocation, Python callbacks, or a safepoint. Recovery into an
   existing frame skips the clear. The threaded interpreter needs no
   additional persistent dispatch argument.
3. **Return or unwind.** Restore the caller from the saved continuation and
   pop the callee as a unit. A normal return carries the result in the
   accumulator. An exception first looks for a handler at the raising
   instruction, then uses each saved continuation to locate the caller's
   callsite as it unwinds. Native re-entry must preserve the suspended
   frame and distinguish its frame link from the allocation frontier.

## Operator Continuations

Each active interpreter frame needs at most one operator continuation. While a
method runs, the caller is suspended. An operator invoked by that method uses
its own active frame, including during recursion. The method's arguments
are bound into the callee. Continuation state stays with the caller until the
operation finishes.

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

A frame-aware walker visits the frame's tagged slots, the header's tagged
caller code reference, and the active code and accumulator from the
publication record. Raw links, continuation addresses, and padding are
skipped. Native boundary records and pending exception roots remain part of
root discovery. No per-PC interpreter slot-kind map is needed for this
layout. Scanning initialized slots can retain dead tagged values until the
slots are cleared, reused, or popped.

## Compiled Calls

Interpreter and compiled execution share binding decisions. Interpreted
callees receive values in canonical parameter slots. Compiled callees can
receive values in argument registers and overflow locations. Guarded compiled
calls can specialize the binding into moves and loads, with register arguments
kept in registers on the successful path. The precise mixed-mode adapters,
overflow layout, compiled root and recovery metadata, and frame elision
remain separate design work. Native and managed stacks remain separate for
this proposal.

See the [AArch64 JIT calling convention](aarch64-jit-calling-convention.md),
[native boundary contracts](native-managed-boundaries.md), and
[issue #131](https://github.com/runehol/clovervm/issues/131).
