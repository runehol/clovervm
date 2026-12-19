# Development priorities

The VM collects cycles, promotes nursery survivors and repairs published heap
references. The next compiler work can use those [runtime contracts](architecture.md#tracing-and-safepoints).
The main constraint is where generated code can safely stop and expose its
live values.

## Recommended compiler priorities

1. **Service pending collections in compiled loops.** The interpreter polls
   at loop jumps. The [JIT translator](../src/jit/core_bytecode_translator.cpp)
   recognizes those bytecodes but still lowers them as ordinary branches.
   Start with a side exit that reconstructs a committed interpreter state.
   Exercise a moving collection with live loop-carried references and verify
   the next iteration sees the repaired values without repeating effects.
2. **Extend arithmetic coverage.** This can proceed alongside loop polling.
   Guarded operations that can exit before
   committing effects can reuse existing recovery machinery. Use N-body and
   Mandelbrot to evaluate floating-point specialization. Preserve Python
   results and exceptions on fallback, and account for boxing when values
   escape. The [benchmark table](../README.md#benchmarking) measures the
   interpreter. Measure compiled execution separately.
3. **Specialize reads, then writes.** Guard layout and lookup assumptions.
   A compiled store needs the same [pre-store barrier](generational-write-barriers.md)
   as its interpreter equivalent, including the correct backing object when
   a container grows. A collection can clear a remembered record or promote
   a young owner. Recheck any optimization that crosses a safepoint.
4. **Broaden calls.** Distinguish a side exit before a call from a return to
   compiled code after collection. The latter requires writable roots for
   every live managed value, a published continuation and reloads on return.
   [Published constants](../tests/test_jit_code_object.cpp) already participate
   in collection. Registers, spills and compiler temporaries need separate
   treatment.

The [JIT roadmap](jit-near-term-roadmap.md) owns compiler sequencing and
acceptance tests. Compilation itself still runs without safepoints. Audit
[compiler references](../src/jit/compilation_session.h) before allowing one.

## Work that can proceed independently

- **Python protocols.** Make [descriptor binding](descriptor-execution.md),
  [call adaptation](function-call-adaptation.md) and [iteration](iteration-plans.md)
  explicit enough to guard or exit before invoking Python. Native callbacks
  must keep live arguments rooted across reentry.
- **Cycles and suspended state.** Tracing can reclaim unreachable cycles.
  [Recursive container repr](https://github.com/runehol/clovervm/issues/180)
  still needs a recursion guard, and [exception chaining](https://github.com/runehol/clovervm/issues/181)
  needs Python's cycle rules. Generators need a scannable suspended frame
  and defined resume, exception and close behavior.
- **Runtime robustness.** Keep [frame limits](https://github.com/runehol/clovervm/issues/179)
  and [allocation failure](https://github.com/runehol/clovervm/issues/157)
  separate from collection scheduling. Recovery after forwarding starts
  requires a collector-specific failure strategy.
- **Library work.** Use the [module checklist](stdlib-module-bringup-checklist.md)
  and [small tasks](small-tasks.md) for bounded changes. Weak references
  support lifetime tests. Callbacks and finalizers still need an ordering
  and reentry contract.

Use [collection samples](generational-copying-gc-implementation.md#pressure-accounting-and-collection-statistics)
to investigate survival, copying and stable occupancy before changing
collection policy. Keep benchmark results separate from correctness runs
with the remembered-set verifier or forced collection.
