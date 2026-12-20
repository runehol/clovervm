# CloverJIT

This standalone Lean project models [JIT register allocation materialization](../../doc/jit-register-allocation-materialization.md).
The first [implementation slice](../../doc/jit-register-allocation-materialization-implementation.md#11-locations-phases-and-copies)
defines the inputs and outputs of transfer lowering. The effect
specification and lowering algorithm are still ahead.

## Build

Run from the repository root with the pinned Lean 4.35.0 toolchain.

```sh
cd proofs/jit
lake build
```

The default target checks the model and examples with warnings treated
as errors. The project uses only the bundled Lean libraries and builds
independently of the VM.

## Transfer model

[Transfer.lean](CloverJIT/Transfer.lean) defines a parallel phase as a
list of assignments between program locations of one register class.
Each destination occurs at most once per phase. A later phase may write
the same destination again.

Inserted copies can also use the reserved scratch registers. A move
takes two registers of the same class. Loads and stores connect one
register to one abstract stack slot.

[TransferExamples.lean](CloverJIT/TransferExamples.lean) constructs legal
phases and copies, proves that two writes to one destination cannot form
a phase, and checks the expected Lean diagnostics for ill-typed operands.
