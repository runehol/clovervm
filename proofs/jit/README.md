# CloverJIT

This standalone Lean project models [JIT register allocation materialization](../../doc/jit-register-allocation-materialization.md).
The [verification record](../../doc/jit-register-allocation-materialization.md#verification-record)
summarizes the proof audit, differential comparisons and production checks.

The Lean runner uses [version 2](../../doc/jit-register-allocation-materialization.md#aarch64-differential-notation).
The C++ runner and shared fixtures still use [version 1](materializer-differential-format.md)
until the [stage 5 migration](../../doc/jit-materializer-cross-class-implementation.md#stage-5--c-core-and-differential-comparison).

## Build

Run from the repository root with the pinned Lean 4.35.0 toolchain.

```sh
cd proofs/jit
lake build
```

The default target checks the model, examples, proofs and axiom audit
with warnings treated as errors. The project uses only the bundled Lean libraries and builds
independently of the VM.

## Materializer differential runner

From `proofs/jit`, run the [v2 example](fixtures/example.json) and compare
the result with its [expected CFG](fixtures/example.expected.json).

```sh
lake exe materializer_lean fixtures/example.json
```

The runner writes a single symbolic CFG to stdout. On failure it writes
a diagnostic to stderr and exits nonzero. The default build compiles the
runner and its tests. Run the tests separately from the same directory.

```sh
lake exe materializer_format_tests
lake exe materializer_runner_tests
lake exe materializer_cli_tests
```

The [decoder](CloverJIT/MaterializerDifferential/Format.lean) checks typing
and stack extents for each complete scheduled sequence. The
[runner](CloverJIT/MaterializerDifferential/Runner.lean) calls `transformCFG`
and serializes original blocks and helpers in resolver copy order.
The [mixed cycle](fixtures/mixed-cycle.json) uses two slot indices for
the same bytes. Its [expected copies](fixtures/mixed-cycle.expected.json)
retain the exact indices. The [widths fixture](fixtures/widths.json)
checks that scratch saves use the incoming value's width in the
[expected output](fixtures/widths.expected.json).
The JSON adapters are outside the proof and axiom audit.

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

## Transfer effects

[TransferEffect.lean](CloverJIT/TransferEffect.lean) traces a program
destination back to its origin using one lookup per phase in reverse
execution order. Each inserted copy forms a singleton phase. The result
can name a scratch register if its initial contents reach a program
destination.

[TransferEffectExamples.lean](CloverJIT/TransferEffectExamples.lean)
compares simultaneous and sequential reads, checks a swap with and
without its save, and follows a stack copy through SIMD scratch.

## Composition

[Composition.lean](CloverJIT/Composition.lean) collects destinations in
first-appearance order and traces each through the full sequence.
`compose` returns one parallel transfer with proofs of unique destinations
and no identity writes.

[CompositionExamples.lean](CloverJIT/CompositionExamples.lean) checks
ordered assignments and effects for cancellation, reinsertion, fan-out
and a spill followed by a fixed operand copy.

[CompositionProofs.lean](CloverJIT/CompositionProofs.lean) proves
`compose_correct` for every sequence and destination. Cancelled
writes and absent destinations share the identity case. The separate
`compose_locations` theorem shows that both endpoints of each retained
assignment occur in the input. [Audit.lean](CloverJIT/Audit.lean) checks
the transitive axiom dependencies of these claims in the default build.

## Resolution

[Resolver.lean](CloverJIT/Resolver.lean) defines `lowerSequence` as
composition followed by resolution. Each step selects a bounded index,
emits copies, removes one assignment and updates the surviving sources
and readiness flags. The proof of `step_length` justifies recursion on
the pending list length, including steps that break cycles.

[ResolverExamples.lean](CloverJIT/ResolverExamples.lean) checks exact
copy order, compares origins at every input endpoint and recomputes
readiness throughout each example. These checks cover both register
classes and include the intermediate swap state where the remaining
assignment reads `saved`.

### One resolver step

[ResolverInvariants.lean](CloverJIT/ResolverInvariants.lean) proves that
initialization establishes `ValidPending` and every step preserves it.
When selection finds no ready assignment, the pending sources form a
permutation of the destinations. This leaves `saved` free to break a cycle.

[ResolverProofs.lean](CloverJIT/ResolverProofs.lean) proves `step_correct`.
For every program destination, tracing through the remaining parallel
phase and then the emitted copies recovers the original pending source
or the untouched location.

## Whole-sequence correctness

[SequenceProofs.lean](CloverJIT/SequenceProofs.lean) proves two properties
for every uninterrupted transfer sequence in either register class.

- `lowerSequence_correct` proves that every program destination has the
  same origin after the sequential copies as after the scheduled phases.
  The proof follows the resolver's recursion and then applies composition
  correctness.
- `lowerSequence_locations` proves that every program register or stack slot
  read or written by the copies occurs in the input sequence. Only scratch
  registers are exempt.

[SequenceExamples.lean](CloverJIT/SequenceExamples.lean) shows why both
properties matter. Loading an unrelated stack slot into scratch preserves
the empty schedule's effect while violating the location requirement.

## Block lowering

[Block.lean](CloverJIT/Block.lean) schedules the transfers attached to an
allocated block, then maps sequence lowering over each position. An edge
position identifies a terminator arm, so two arms can share a target and
still carry different transfers.

[BlockProofs.lean](CloverJIT/BlockProofs.lean) checks exact phase coverage
against the original attachments independently of effect equality.
`materialize_sound` establishes equal block descriptions and confines each
copy's program locations to the same position and register class. The
structural theorems preserve body instruction order, the terminator kind
and ID, and all targets.

[BlockExamples.lean](CloverJIT/BlockExamples.lean) includes a lone terminal,
a branch with equal targets, both classes on an unconditional edge and a
misplaced load from a slot used elsewhere in the block.

## Assembly and CFG lookup

[Assembly.lean](CloverJIT/Assembly.lean) maps each allocated block to an
original with lowered arms. A nonempty arm owns one helper identified by
the source block and arm. `followArm` reads the projected terminator and
looks up the helper it names, recovering the copies and final target.

[AssemblyProofs.lean](CloverJIT/AssemblyProofs.lean) connects those lookups
to the input CFG.

- `helper_correspondence` pairs each helper with exactly one referring arm.
- `followArm_correct` recovers the exact materialized edge, including both
  classes of copies. `followArm_target` recovers the allocated target.
- `transformCFG_sound` proves effect equality and location preservation
  against the input phases at each position of each present source block.
- `transformCFG_targets` proves that if every input target exists, every
  emitted branch resolves, including the final branch of each helper.

[AssemblyExamples.lean](CloverJIT/AssemblyExamples.lean) exercises a
self-edge with SIMD copies, equal targets with distinct helpers and a
common exit swap cancelled on only one arm.

The proofs start at the allocated CFG and end at the projected Lean CFG.
Allocator correctness, physical register and frame mappings, C++ algorithm
correspondence and machine code emission remain outside these theorems.
