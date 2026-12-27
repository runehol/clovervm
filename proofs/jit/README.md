# CloverJIT

This Lean project models [JIT register allocation](../../doc/jit-register-allocation.md)
and [transfer materialization](../../doc/jit-register-allocation-materialization.md).

- [`allocation_correct`](CloverJIT/Allocation/Correctness.lean) starts from a
  well-formed, feasible scan. Under the target and frame layout laws, every
  permitted strategy completes, its trace replays, projected occupants do
  not interfere and publication agrees with the scan.
- [`allocation_materialize_sound`](CloverJIT/Allocation/Materialization.lean)
  additionally assumes that block exits match the scan. Each materialized
  block refines its published parallel schedule, including every outgoing arm.

The [proof boundary](../../doc/jit-register-allocation.md#verification-and-limitations)
leaves scan fidelity and instruction semantics to the scanner and backend.
Differential tests compare the implementations at two boundaries. The
[allocator](#allocation-problem-format-v1) consumes a scanned problem.
The [materializer](materializer-differential-format.md) consumes a graph
and transfer schedule independently of the allocator's strategy.

## Build

Run from the repository root with the pinned Lean 4.35.0 toolchain.

```sh
cd proofs/jit
lake build
lake build CloverJIT.Audit
```

The default target checks the model, examples, proofs and axiom audit
with warnings treated as errors. The project uses only the bundled Lean libraries and builds
independently of the VM.

[Clang Debug CI](../../.github/workflows/cmake-multi-platform.yml) builds
the project and runs `allocator_format_tests`, `allocator_runner_tests` and
the three materializer suites below. It compares both Lean runners with
their C++ counterparts and runs the materializer Python suite and 100
generated comparisons at seed 4200. The [full campaign](materializer-differential-format.md#bounded-hypothesis-campaigns)
uses five seeds and runs separately.

## Allocation problem format v1

The [example](fixtures/allocation.json) contains the entire input to
packing. Run `lake exe allocator_format_tests` from `proofs/jit` to check the
[decoder](CloverJIT/AllocationDifferential/Format.lean) and the example.
The decoder checks `Config.Valid` and `WellFormed`. A well-formed problem
with conflicting fixed locations or insufficient registers still decodes.
Use `Problem.feasible` to check it separately.

The [C++ problem decoder](../../tests/allocation_differential/format.cpp)
reads the same five fields into an allocation target, fixed cells, frequency
intervals and a live range scan. It checks well-formedness before returning.
The caller checks feasibility separately. The problem decoder takes only the
problem fields. Action decoding belongs to the runner.

The five problem fields below are required. Fixtures can also supply an
optional [actions array](#explicit-allocation-actions). Unknown fields are rejected.
Instruction and edge IDs fit unsigned 32 bits, including in action anchors.
Frame offsets are signed 32-bit byte displacements. Other integers must fit
unsigned 64 bits. Each occurrence must also leave room for the next
Early position, so the largest occurrence position is 2⁶⁴ − 3.

- `version` is 1.
- `target` gives the `gpr` and `simd` pools and a `fixed_cells` array.
  Each pool gives the ordered `allocatable` register numbers and two
  distinct reserved numbers, `saved` and `temporary`. Numbers range from
  0 to 63. Each fixed cell has a `kind` (`frame_header`, `incoming_parameter`
  or `outgoing_call_argument`), a signed `byte_offset` and a `size` of 4, 8 or
  16 bytes. Only the allocator creates spills. Only cells referenced by fixed occurrences participate in
  `WellFormed`. Those extents must be identical or disjoint regardless of timing.
- `frequencies` is a nonempty array of `[start, frequency]` pairs.
  Starts are strictly increasing even positions beginning at zero.
  Frequencies range from 1 to 10⁹. Each applies until the next start,
  with the last applying to all remaining positions. The decoder
  coalesces adjacent runs of equal frequency. For example,
  `[[0, 1], [6, 10]]` gives positions 0–5 frequency 1 and positions
  6 onward frequency 10. The [weight calculation](CloverJIT/Allocation/Frequency.lean)
  uses the frequency at each marked occurrence's position.
- `live_ranges` contains each range's `type` and ordered `occurrences`.
  An occurrence supplies a numerical `position` (even Early, odd Late),
  explicit `kind` (`def` or `use`), `anchor` and `requirement`. Anchors are `["result", instructionId]`,
  `["edge_argument", edgeId, index]` or `[kind, instructionId, index]`
  for `operand`, `temporary` and `clobber`.
- `connections` lists `["block_edge", argumentAnchor, parameterAnchor]`
  and `["same_as_input", inputAnchor, resultAnchor]` in packing order.
  An edge connects an edge argument to a parameter result. A reused
  operand and its result must name the same instruction. The decoder
  retains only the IDs and index needed to reconstruct both anchors.
  Each connection generates one merge request. In the example, the ranges
  feeding parameter 12 overlap, so reversing the two edge connections
  changes which one joins the parameter's bundle.

Requirements are `any_location`, `any_location_prefer_register`, `any_register`
or a typed fixed location. The two flexible forms accept identical locations.
Only the second contributes register benefit. Register-only requirements
always contribute benefit and fixed stack locations never do.
The types `gpr32_raw`, `gpr64_raw`, `gpr64_tagged`, `simd64` and `simd128` use the
materializer prefixes `w`, `x`, `t`, `d` and `q` respectively. For example,
`x0` selects GPR 0 and `xstack0` selects the first fixed cell.

## Allocator inspection runner

From `proofs/jit`, inspect the initial assignment after packing and run
the CLI and summary checks.

```sh
lake exe allocator_lean fixtures/allocation.json
lake exe allocator_runner_tests
```

The [runner](CloverJIT/AllocationDifferential/Runner.lean) writes one JSON
object to stdout. Invalid input produces a diagnostic on stderr and a
nonzero exit code. Well-formed infeasible problems produce an inspection
with `feasible` set to false.

In the [expected output](fixtures/allocation.expected.json), `bundles[i]`
gives the allocation type and ordered anchors. The corresponding
`assignment[i][j]` describes slice `j` of bundle `i`. Both indices start at
zero. Initially each bundle has one unassigned slice.

The first occurrence anchor identifies the bundle throughout allocation.
Packing preserves globally unique anchors and every bundle starts with a
definition, so ties are impossible. Both runners should order bundles by
this anchor, first by kind (`operand`, `result`, `temporary`, `clobber`,
`edge_argument`), then by numeric ID and finally by numeric index where
present. This leaves occurrence order within each bundle unchanged.

- `begin` and `end` delimit a half-open range of occurrence indices.
  `incoming` and `outgoing` are optional transfer positions. Each pair in
  `coverage` is a half-open interval of physical positions.
- `requirement` gives the intersection of the selected requirements.
  An empty slice accepts `any_location`. For `incompatible` slices,
  `first_incompatible` identifies the first conflicting occurrence by
  index in the bundle. Otherwise the index is null.
- `splittable`, `rank` and `weight` report the allocator's own calculations.
  `location` is null until placement. Physical locations use the input
  spelling. Logical spills use `{"spill": 0, "size": 8}` for the first
  eight-byte slot. Each size class starts at zero. A placement may reuse
  an available slot or create the next slot in that class. Skipping an
  index rejects the action and leaves the assignment unchanged.

Bundle 0 illustrates why a feasible problem can contain an incompatible
slice. Its first occurrence requires `xstack0` and occurrence 3 requires
`x0`. The slice can split to satisfy both.

### Explicit allocation actions

Run `lake exe allocator_lean fixtures/allocation-actions.json` to inspect
[an eviction and retry](fixtures/allocation-actions.json). The temporary
takes `x0` from two lower-ranked slices. An attempt to reclaim `x0` fails,
then both displaced slices take `x1` at disjoint positions.

Each entry of `actions` names one operation. For example, these actions
split the first bundle of [the packing example](fixtures/allocation.json)
before an independent definition and place both children.

```json
[
  {"split": {"bundle": ["result", 10], "slice": 0, "index": 2, "transfer": null}},
  {"place": {"bundle": ["result", 10], "slice": 0, "location": "xstack0"}},
  {"place": {"bundle": ["result", 10], "slice": 1, "location": "x0"}}
]
```

- `bundle` is the first anchor of a packed bundle. `slice` selects its current slice at
  the time of the action. A split replaces that slice with two children.
- A split's `index` is an absolute occurrence index in the immutable
  bundle. Supply a numerical transfer position within a value or `null`
  before an independent definition.
- A placement uses the same physical or logical location spelling as the
  output. Lean checks suitability, interference and eviction priority.

The top-level `assignment` remains the initial state. When `actions` is
present, `steps` contains one `{accepted, assignment}` object per attempt
in order. Rejection leaves the assignment unchanged and execution continues.
A missing slice, illegal cut or prohibited placement is a rejected attempt.
An unknown bundle, invalid location spelling or wrong allocation type
prevents decoding. The CLI fails without emitting any partial result.

Both decoders enforce the [32-bit index bound](../../doc/jit-register-allocation.md#bounding-32-bit-indices)
used by the C++ scanner. Twice the occurrence count plus the sum of live
range lengths must be at most `2^32`. Absolute positions may be larger.

Both decoders require 32 bytes of signed 32-bit displacement space per
explicit action below zero, independent of fixed cell offsets.
This conservative bound covers one 16-byte spill and up to 15 bytes of
alignment padding, even if every action creates a fresh slot.

For differential testing, run `allocator_lean --compact FILE`. This uses
the same action loop and returns `feasible`, `bundles`, an `accepted` array
of booleans in attempt order and the **final** `assignment`. Missing or
empty `actions` give an empty array and the initial assignment. Compact
mode skips intermediate snapshots and includes [automatic publication](#automatic-publication)
for a complete result.

### Reference allocation

Run the [reference strategy](CloverJIT/Allocation/ReferenceStrategy.lean)
from the initial assignment after packing.

```sh
lake exe allocator_lean --reference fixtures/allocation.json
```

The runner validates any fixture actions but leaves the strategy to choose
its own steps. It selects the first pending slice in bundle and slice order,
tries a required fixed location or probes registers in target order, then
tries a fresh spill slot if allowed or a legal split otherwise. Placement
can evict lower-priority occupants.

The [example result](fixtures/allocation.reference.expected.json) contains
the packed bundles, feasibility, final `assignment` and a `trace` of successful
actions in fixture format. The example splits bundle `["result", 10]` at index 1
with a transfer at position 4, then makes three placements.

- `outcome: "complete"` means every slice has a location.
- `outcome: "blocked"` includes a `blocked` object identifying the bundle and
  current slice for which no legal action exists. The assignment and trace
  show the state reached before that decision. This is a successful CLI run.

To inspect intermediate assignments, put the trace in the fixture's
`actions` field and run the default inspection mode.

### Allocation search

From `proofs/jit`, compare the reference strategy with a bounded depth-first
search using the same packing, problem and eviction weights.

```sh
lake exe allocator_lean --search 100 fixtures/allocation-reload.json
```

The [example report](fixtures/allocation-reload.search.expected.json)
shows a reload moving from position 4 (frequency 10) to position 2
(frequency 1). The estimated cost drops from 40 to 4. Both allocations
emit one load.

The nonnegative limit counts distinct assignments, including the initial
state. The runner validates supplied actions but starts from scratch.
Search requires eight-byte allocation types so every potential spill fits
the fixture frame. Other modes still accept narrower and wider types.

- `search` reports the limit, distinct states visited, completions,
  duplicate visits and unfinished dead ends. `limit_reached` becomes true
  only when another unseen state would exceed the limit. The limit bounds
  visits, not the number of successors generated at a single state.
- `reference` contains the reference score and counts, or `null` if blocked.
  The search budget does not apply to the reference run.
- `best` contains the lowest score found, counts, trace, assignment and
  publication. Ties retain the first trace. Copy `best.trace` into the
  input's `actions` to inspect every step. A null `best` means no complete
  assignment was found within the budget. Check `limit_reached` to
  distinguish truncation from exhaustion.

The [scorer](CloverJIT/AllocationDifferential/Cost.lean) weights each count
by estimated execution frequency. Each move, emitter fixup and marked stack
occurrence costs one unit. Each load and store costs four. Split and edge
phases are lowered independently, so cancellations across phases can make
the actual emitted sequence shorter.

### Differential scan validation and packing

After building Lean and the Debug C++ targets, run these commands from the
repository root.

```sh
python3 -m unittest discover -s tests/allocation_differential
python3 tests/allocation_differential/compare.py proofs/jit/fixtures/allocation-blocked.json
```

When invoked directly, `allocator_cpp FILE` accepts optional split and placement
actions and reports feasibility, bundles, acceptance bits and the final
assignment in C++ bundle order. Complete partitions also report `publication`
before graph attachment, using the same typed locations and destination-first
moves as Lean. Spill indices follow the fixed cells. The runner reports
`publication_error` if a used spill has an unsupported width.

Each action selects a slice by its current
partition index. An unknown bundle fails the fixture. A missing slice or
illegal cut adds
`false` to `accepted` and leaves the partition unchanged.

The [comparison harness](../../tests/allocation_differential/compare.py)
passes the same problem and actions to `allocator_lean --compact` and
`allocator_cpp`. Both runners must agree on fixture rejection. For decoded
fixtures, the harness compares feasibility, one acceptance bit per attempt
and the final assignment. With no actions this checks the initial state.
It pairs each bundle with its active partition before sorting bundles by
first anchor. Occurrence and slice order within each bundle must match.
The [split tests](../../tests/allocation_differential/test_splits.py) batch
independent candidate cuts in one fixture and use separate sequences to
exercise changing partition indices.

For complete partitions the harness compares published locations by occurrence
anchor and parallel transfers by split position or edge ID. Move order inside
a parallel transfer is immaterial. Each destination must be unique by storage
identity, even across different typed views of a register or stack cell.
Comparison retains the access type and move direction. Fixed cell aliases
compare by extent and spills by logical slot index. Both runners must report
the expected fixture layout error when a used spill cannot be published.

The harness compares bounds, split points, coverage, requirement, first
incompatible occurrence, splittability, eviction rank, weight and location.
Touching intervals remain distinct. Fixed stack requirements compare by
area, byte offset and width because different fixture indices can name the same
cell. The C++ runner checks the occurrence-to-interval index against the definition
order. It also resolves both endpoints of every translated connection
and checks their anchors against the scan. A translation failure is a
runner error, distinct from rejecting the input.

The [scanner test](../../tests/allocation_differential/test_scanner.py)
runs `JitAllocationScanner.*` and reads each ordered allocation problem
from the GoogleTest JSON property `allocation_problem`. Each scan must be
feasible, agree through packing and initial assignment, and reach
`outcome: "complete"` under `allocator_lean --reference`. The test then
replays the reference trace in both runners. Every action must succeed,
and the final partitions and publications must agree. Replay checks how
the runners apply the same decisions. The production C++ strategy remains
free to choose different slices, locations and cuts.

Set `ALLOCATOR_CPP` and `TEST_CLOVERVM` to use the C++ runner and test
binary outside `build-debug`.

### Shared allocator fixtures

Run `lake exe allocator_runner_tests` after the build. Each input in
[fixtures](fixtures/) has a matching `.expected.json` for inspection,
`.reference.expected.json` for `--reference` or `.search.expected.json` for
`--search` with the recorded limit. Compare parsed JSON, preserving
array order. Inspection includes the full assignment after each action,
including rejected attempts. Reference traces describe Lean's strategy.
Other strategies can make different legal choices.

| Input | What to check |
| --- | --- |
| [Packing](fixtures/allocation.json) and [reversed requests](fixtures/allocation-reversed.json) | The first competing edge wins the merge. |
| [Fan-out](fixtures/allocation-fanout.json) | Both destinations read the same spill slot at position 4. |
| [Eviction](fixtures/allocation-actions.json) | The rejected retry leaves the assignment unchanged. |
| [Spill reuse](fixtures/allocation-spill-reuse.json) | Three allocation types reuse one eight-byte slot. |
| [Blocked](fixtures/allocation-blocked.json) | Reference allocation preserves the successful prefix and reports the pending slice. |
| [Duplicate anchor](fixtures/allocation-duplicate-anchor.json) and [unknown bundle](fixtures/allocation-unknown-bundle.json) | Decoding fails in all three modes. |

An expected file containing `{"decode_error": true}` tells the test harness
to require a failed invocation with empty stdout. The CLI writes the
diagnostic to stderr. Its wording is specific to each implementation.

### Automatic publication

Inspection, compact and reference modes publish the final assignment when
every slice has a location. Inspection and compact modes use the state
after the last attempted action.
In reference mode it is the strategy's completed result. Search publishes
its best completion under `best.publication`. Each publication contains
three arrays.

- `occurrences` pairs each anchor with its typed physical location.
- `splits` groups parallel moves by numerical `position`.
- `edges` groups parallel moves by `edge` ID.

Each move is `[destination, source]`. All moves in a group read the incoming
state. Publication drops identities and omits empty groups. In the
[reference result](fixtures/allocation.reference.expected.json), position
4 loads `x0` from `xstack0`. Edge 7 already has its argument in `x0`, so
only edge 8 needs a move from `x1` to `x0`.

Incomplete and blocked runs omit publication. If a completed assignment
uses a spill of another width, the runner preserves the result and returns
`"publication_error": "unsupported_spill_width"` in place of `publication`.
The [agreement theorem](CloverJIT/Allocation/Correctness.lean) applies to
the Lean publication before JSON serialization.

### Allocator fixture frame layout

The [fixture layout](CloverJIT/AllocationDifferential/FrameLayout.lean)
projects eight-byte spills into the allocator-owned spill area. Slot `i`
starts at `-8 * (i + 1)` and has fixture index `fixed_cells.length + i`.
Fixed cells in other areas cannot displace it.

The executable `EightByteSpills` check applies to the spill slots used by
the assignment. Fixed cells and register assignments retain their existing
widths. GPR64Raw, GPR64Tagged and SIMD64 share the same slot numbering.
`frameLayoutLaws` proves alignment, stable offsets and disjoint storage for
distinct spill slots and fixed cells. Inspection and reference allocation
still report logical spill IDs. Action decoding reserves enough signed
offset space for one aligned spill per action.

## Materializer differential runner

From `proofs/jit`, run the [v3 example](fixtures/example.json) and compare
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
[runner](CloverJIT/MaterializerDifferential/Runner.lean) materializes and
assembles each input block once. It uses the same `projectOriginal` and
`projectHelper` functions as the CFG lookups, emitting originals before
helpers and preserving resolver copy order.
The [mixed cycle](fixtures/mixed-cycle.json) uses the same byte offset in
the header and outgoing argument area. Its [expected copies](fixtures/mixed-cycle.expected.json)
retain the exact indices. The [widths fixture](fixtures/widths.json)
checks that scratch saves use the incoming value's width in the
[expected output](fixtures/widths.expected.json).
The JSON adapters are outside the proof and axiom audit.

### Checking the C++ implementation

The [C++ runner](../../tests/materializer_differential/runner.cpp) and
[production driver](../../src/jit/regalloc/allocator.cpp) call the same
`materialize_cfg`. The runner supplies explicit schedules, checks the
emitted copies and serializes the graph before layout and machine code
emission. A phase can read one register class from a stack slot and write
another to that same slot when their lifetimes meet at the transfer.

After building Lean, run `ninja -C build-debug check_materializer_cpp`
from the repository root with a configured Debug build. Follow the
[comparison instructions](materializer-differential-format.md#comparing-both-runners)
to check both runners against the hand-written graphs. The
[seeded campaigns](materializer-differential-format.md#bounded-hypothesis-campaigns)
compare the runners directly. These checks cover eight-byte accesses.
The Lean width fixture exercises narrower and wider accesses separately.

## Transfer model

[Transfer](CloverJIT/Transfer.lean) gives each `Transfer` one
`AllocationType` shared by its source and destination. A `ParallelTransfer`
can mix types. Its destinations must have distinct program storage keys.
All sources read the incoming state. A `Sequence` runs these phases in order.

For example, one phase can read an eight-byte stack slot as SIMD and
replace its contents with a GPR value.

```text
{ d0 ← slot, slot ← x1 }
```

The load must precede the store. A later phase can read the slot as a
64-bit GPR value. Reading it as SIMD again would require another write.
The same rule applies to registers. Writing `w1` and then reading `x1`
requires a width conversion outside the transfer sequence.

### Target and allocator obligations

The generic `Target` supplies typed accesses and their storage projections.
The [AArch64 types](CloverJIT/AArch64.lean) and
[fixture target](CloverJIT/MaterializerDifferential/Target.lean) illustrate
the distinction. Register storage uses class and index. Stack storage uses
area, byte offset and access width.

- `ValidSequence` requires a legal incoming typing and compatible storage.
  Interfering program locations mentioned anywhere in the sequence must
  have equal storage keys. Stack extents must be identical or disjoint.
  `ValidSchedule` checks this at each complete block position.
- The CFG soundness proof assumes reflexive interference and `ScratchSafe`.
  Saved and temporary registers must be separate across all types and
  disjoint from all program storage. Within each role, interfering accesses
  must share a storage key.

The allocator must reserve scratch registers even for live values absent
from the transfers. The JSON decoder rejects explicit uses of reserved
registers. Its symbolic program register domain still contains every
`Fin 64` index, so decoding cannot establish physical separation for that
whole domain.

## Semantics and refinement

[TransferEffect](CloverJIT/TransferEffect.lean) projects the schedule
(`ofSchedule`) and emitted copies (`ofCopies`) into a common `Trace`.
Each copy becomes a singleton phase. `execute_eq_origin` connects forward
execution to looking up a final cell's incoming origin backwards.

[Inference](CloverJIT/Inference.lean) tracks types forward, collecting the
incoming requirements of reads before writes. The
[proofs](CloverJIT/InferenceProofs.lean) show that inference accepts
exactly the type-consistent traces and returns the least sufficient typing
(`inferTypes_correct`, `inferTypes_minimum`).

[Refines](CloverJIT/Refinement.lean) requires equal final program origins,
a type-consistent input and legal output reads for every legal input
typing. Scratch destinations are unobserved, but a scratch origin reaching
a program destination remains visible. `Refines.values` and `Refines.types`
give final value and type agreement. `Refines.locations` limits output
program storage to locations mentioned by the input.

## From phases to copies

1. [Composition](CloverJIT/Composition.lean) collects destinations in
   first-write order, takes each last writer's type and traces its source
   backwards through earlier phases. It drops identities. The
   [composition proofs](CloverJIT/CompositionProofs.lean) connect typed
   lookup to storage origins and prove `compose_refines` and `compose_optimal`.
2. [Pending](CloverJIT/Pending.lean) tracks whether each destination still
   has readers. [ResolverStep](CloverJIT/ResolverStep.lean) emits a ready
   assignment or breaks a cycle. [Cycle](CloverJIT/Cycle.lean) finds the
   reader that supplies the type of the old value to save. A stack-to-stack
   copy can still use the temporary while the save is live.
   [Substitution](CloverJIT/Substitution.lean) redirects reads to a save
   or reuses a load into a program register.
3. [Resolver](CloverJIT/Resolver.lean) removes one pending assignment per
   step. The [invariants](CloverJIT/ResolverInvariants.lean) and
   [resolver proofs](CloverJIT/ResolverProofs.lean) establish that each
   emitted prefix followed by the remaining parallel work refines the
   previous work. `resolve_writes` gives a permutation of the normalized
   program destinations.

[SequenceProofs](CloverJIT/SequenceProofs.lean) combines these results.
`lowerSequence_refines` proves correctness. `lowerSequence_optimal` means
the result requires no more incoming values than any other refinement.
`lowerSequence_writes` counts one program write per changed destination
and zero elsewhere. Scratch operations can add instructions.
`correct_optimal_empty_iff` derives emptiness from correctness and
optimality alone. Independently lowering phase groups is sound
(`lowerParts_refines`), though joint lowering can remove work across groups.

## Independent verification

The executable verifiers share [sparse symbolic execution](CloverJIT/SparseOrigins.lean).
Neither imports composition or resolution. The proofs relate the sparse
entries to functional origins. Missing entries denote unchanged storage.

| Entry point | Acceptance criterion |
| --- | --- |
| [`verifyRefinement input output`](CloverJIT/Verification.lean) | `verifyRefinement_correct` characterizes `Refines` for arbitrary traces. Check the output under the input's minimum typing and compare program origins. |
| [`verifyJoint scratch s cs`](CloverJIT/JointVerification.lean) | [`verifyJoint_correct`](CloverJIT/JointVerificationProofs.lean) characterizes `Correct ∧ Optimal ∧ MinimalWrites`. Restrict reads to incoming origins needed by changed destinations, compare program origins and count program writes before cancellation. |

## Blocks and CFG assembly

[Block](CloverJIT/Block.lean) joins entry transfers to the first instruction
or terminator and prepends exit transfers to each outgoing arm.
`materialize` applies `Block.map lowerSequence` to that schedule.
[BlockProofs](CloverJIT/BlockProofs.lean) checks coverage against the
independent `phasesAt` traversal. `materialize_sound` establishes
`Block.Refines` with the original instruction IDs and targets intact.

[Assembly](CloverJIT/Assembly.lean) maps over CFG lookup. Each nonempty
arm gets a helper identified by source block and arm. Empty arms go
directly to their targets. In [AssemblyProofs](CloverJIT/AssemblyProofs.lean),
`transformCFG_sound` relates input phases to copies recovered through
the emitted CFG at each position. `Option.Rel` requires matching absence
as well as refinement at present positions. `transformCFG_targets`
separately assumes that all input targets resolve.

The [audit](CloverJIT/Audit.lean) guards the exact axiom dependencies of
the public claims. The model takes the allocation schedule as given and
leaves instruction semantics, physical register reservation and native
emission to the surrounding compiler.
