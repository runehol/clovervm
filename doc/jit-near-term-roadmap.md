# JIT Near-Term Implementation Roadmap

| Field | Value |
|---|---|
| Document type | Implementation roadmap |
| Status | Active |
| Implementation | Interpreter loop polls and published constant repair are in place. Compiled polls remain open. |
| Owning layers | JIT lowering and recovery, interpreter reentry and runtime collection policy |
| Supersedes | N/A |
| Scope | Prioritized work that turns the current executable AArch64 JIT slice into a broader and runtime-complete compiler |
| Design authority | [JIT Compiler and IR](jit-compiler-and-ir.md), [JIT Register Allocation](jit-register-allocation.md), [JIT Register Allocation Materialization](jit-register-allocation-materialization.md), [JIT Side-Exit Lowering](jit-side-exit-lowering.md), and [JIT Transition Programs](jit-transition-program.md) |
| Validated against | Original compiler sequence at `f2fe20d8`, GC boundaries at `b47c67f1` |

This roadmap records implementation order rather than adding architecture. The
owning design documents remain authoritative for IR, allocation, recovery,
calling conventions, and publication. Exact opcode coverage remains an
implementation fact; the slices below identify semantic families and the
infrastructure they exercise rather than maintaining an opcode ledger.

## Ordering Principles

Near-term work follows four rules:

1. Keep safepoint and recovery correctness current as compiled execution
   becomes longer-lived.
2. Keep pressure handling current as expression, object, and call coverage
   widens.
3. Extend allocator contracts when the desired code shape depends on location
   choice; do not repair poor allocation with emitter peepholes.
4. Widen through operations that reuse the existing Snapshot, guard, side-exit,
   tagged-fact, and overflow machinery before adding new semantic machinery.

## Implementation Sequence

### 1. Poll Safepoints on Loop Backedges

The [interpreter](generational-copying-gc-implementation.md#interpreter-loop-safepoints)
polls at `LoopJump`, `LoopJumpIfTrue` and `LoopJumpIfFalse` before testing
the condition. The [translator](../src/jit/core_bytecode_translator.cpp)
uses loop backedges to compute block depths for register allocation.
It still lowers the jumps to branches without compiled polls. A long
compiled loop can delay service.

Poll at those explicit bytecode sites. Keep the clear path in generated code.
On a pending request, reconstruct the committed state before the loop jump
and let the interpreter service the poll. Preserve the accumulator and
evaluate the condition exactly once, including on a fall-through iteration.
Leave minor versus full selection to the VM.

Exercise a loop with live references and a pending request. Force relocation
and check both outcomes of a conditional jump, repaired aliases, and absence
of repeated loop-body effects. Also check that a bare poll resumes correctly.

### 2. Complete the Direct Operator Slice

Extend the direct Core path through the remaining common operators whose fast
paths fit the existing guard and side-exit model. Floor division and modulo are
the next arithmetic pair: both need explicit zero and signed-overflow handling,
and floor semantics must be preserved when operand signs differ. Shifts follow
once their negative-count, large-count, and result-growth cases have a precise
fallback contract. Add unary operators where they exercise the same machinery.

Keep boolean-as-integer behavior explicit. Python's bool/bool and mixed bool/int
operators can differ in result type, so broader guards must not silently change
the operation selected or its result type. Exponentiation remains later because
its common cases quickly cross into allocation and arbitrary-precision results.

This slice should extend the existing instruction families and common lowering
functions rather than introducing one-off instructions. Preserve comparison and
branch fusion, tagged-fact propagation, and redundant-guard elimination as the
operator set grows.

### 3. Add Known-Field Access

Add known-offset field loads behind the existing executable shape and validity
guards. This is the first high-leverage object-oriented slice and should reuse
the established runtime exit path.

Guard commoning and motion may begin here, once repeated shape checks exist in
real generated programs. Keep shape and validity checks independently
optimizable as required by their separate Core instructions.

Before adding stores, preserve [remembered coverage](generational-write-barriers.md#store-invariant)
for each affected owner. A guard can exit before a store. After the store,
the continuation must reflect the completed mutation. Test an old receiver
with a young child across a minor, then repeat after remembered-set reset.

### 4. Broaden Compiled Calls

For JIT-to-JIT calls, move ownership of return-address and return-`CodeObject`
spilling from the caller to the callee. The caller should transport that return
context in the compiled calling convention; the callee materializes canonical
frame-header cells only when its own calls, safepoints, exits, or register
pressure require them. A leaf function can then keep the return context in
registers and return without frame-header stores.

General calls still require managed frame-header construction, stack-passed
arguments, recovery of interpreter state, [stack maps](jit-register-allocation.md#stack-maps)
for continuing safepoints, exception dispatch and runtime call adaptation. Those boundaries
remain later work rather than being inferred from the restricted trusted-call
path.

Semantic IR, inference, inlining, and polymorphic partition realization remain
deferred until the direct Core path has broader executable coverage and
measurement shows that frontend inference would pay for its compilation cost.

## Measurement and Review

Before tuning allocator heuristics or adding broad optimization machinery,
record compact per-compilation statistics for:

- Core and MachineSSA instruction counts;
- side-exit count, unique transition-program count, and transition bytes;
- hot and cold machine-code bytes;
- moves introduced by guards, block edges, splits, and spills;
- allocator evictions, splits, spills, and compilation failures;
- compilation time by major phase.

Use N-body and Mandelbrot for floating-point work. Compare JIT-on and
interpreter results on the same revision, check actual compiled coverage
and record collection counts. A loop that defers pending GC until return
can change both timing and peak occupancy.

Use iterative Fibonacci as the narrow loop-code baseline. It currently checks
the combined quality of loop-carried allocation, guard elimination, fused
comparison branches, and overflow side exits. Preserve its emitted-code shape
and compare it with both CPython and the barrier-protected C++ reference, but do
not optimize specifically for that one loop.

Use those counts to decide when to intern transition programs. If distinct
bindings emit byte-identical finalized `TransitionInstruction` sequences,
publish one untagged payload for the equivalent group and then merge any cold
stubs that become identical. Program comparison must occur after physical
input locations are bound; Snapshot or region identity alone is not
sufficient.

A small representative compilation corpus is preferable to a large set of
tests that merely restate instruction construction. Execution tests should
cover semantic branches and exits; structural tests should pin only valuable
contracts such as fused branches, eliminated transfers, shared cold exits, and
calling conventions.

Revisit this sequence when measurements show a different dominant cost, when a
slice exposes a missing architectural contract, or when the runtime transition
work changes the required ordering. Completed detail belongs in the owning
design or implementation ledger rather than accumulating indefinitely here.
