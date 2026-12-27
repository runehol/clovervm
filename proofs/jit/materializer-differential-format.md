# Materializer Differential Format v3

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Differential fixtures for JIT materialization before layout and fallthrough elimination |
| Owning layers | Lean and C++ validate fixtures and serialize results. C++ checks projection invariants. Python compares the two results. |
| Stack displacement | Signed 32-bit bytes |
| Supersedes | Version 2 (eight-byte slot offsets) |

The [materializer](../../doc/jit-register-allocation-materialization.md)
takes an allocated CFG with parallel transfers and produces a CFG with
sequential copies and helper blocks. This test format describes just that
boundary. Original instructions are opaque IDs. The comparison covers
transfer lowering and CFG structure. Instruction semantics and allocation
decisions are outside its scope.

The [shared fixtures](../../tests/materializer_differential/fixtures/)
use `x` and `d` for eight-byte accesses. The [Lean width fixture](fixtures/widths.json)
also exercises `w` and `q`. Lean uses `t` for `GPR64Tagged` values.
The C++ fixture runner and Python comparator accept only `x` and `d`.
[Production AArch64](../../doc/jit-register-allocation-materialization.md#aarch64-instantiation)
supports `GPR64Raw`, `GPR64Tagged` and `SIMD64`.

Both runners reject earlier versions. To migrate a version 2 fixture, replace
each `offset` with `byte_offset` equal to eight times the old value. The
result must fit a signed 32-bit integer. Set `version` to 3.

## Running the materializers

Follow the [GC runner convention](../gc/differential-format.md#run-configuration).
On success, write one complete JSON result to stdout and exit zero. On
failure, write a diagnostic to stderr, emit no result and exit nonzero.
A failed runner cannot establish a match or a mismatch.

Run the [Lean runner](README.md#materializer-differential-runner) and
[C++ runner](../../tests/materializer_differential/main.cpp) from the
repository root after building both projects.

```sh
fixture=tests/materializer_differential/fixtures/example.json
proofs/jit/.lake/build/bin/materializer_lean "$fixture" > lean.json
build-debug/tests/materializer_differential/materializer_cpp "$fixture" > cpp.json
```

The Debug `check` target includes [CLI checks](../../tests/materializer_differential/check_cli.cmake)
for the shared example and failure handling.

## Comparing both runners

Run the [comparator](../../tests/materializer_differential/compare.py) from
the repository root with host CPython 3.10 or newer. It uses only the
standard library. Build both runners first. The defaults use the paths above.
Use `--cpp` and `--lean` to select other executables. Set `MATERIALIZER_CPP`
to override the default C++ executable for the Python tests, comparator
and campaign. An explicit `--cpp` takes precedence.

[Clang Debug CI](../../.github/workflows/cmake-multi-platform.yml) sets
`MATERIALIZER_CPP` to the runner in the workflow’s `build` directory.
After the GC checks, it builds the JIT proofs, runs the Lean and Python
suites and runs the 100-example campaign at seed 4200.

```sh
python3 tests/materializer_differential/compare.py \
    tests/materializer_differential/fixtures/example.json \
    --expected tests/materializer_differential/fixtures/example.expected.json
python3 -m unittest discover -s tests/materializer_differential
```

The first command compares one input. Omit `--expected` to compare just
the runners. The [test suite](../../tests/materializer_differential/test_compare.py)
runs every directed fixture with its paired hand-written expectation and
tests the comparator's failure handling. The [mutation tests](../../tests/materializer_differential/test_mutations.py)
first confirm that both runners agree, then change only the captured C++
result. Each change must pass output validation and produce a graph
mismatch against the unchanged Lean result. Mutations cover branch targets,
helper routing and coverage, branch identity, copy order and placement,
missing saves, scratch roles, slot indices, dropped SIMD copies, grouping
by class and using the writer’s type for a cycle save. The
[cross-area case](../../tests/materializer_differential/fixtures/alias_reuse.json)
also checks that replacing a slot with another at the same offset changes
the result because the areas are distinct.

Exit 0 means all requested comparisons matched. Exit 1 means valid symbolic
graphs differed. Exit 2 indicates a runner, output format or invocation
error. A timeout (15 seconds per runner by default), crash or rejection
cannot count as a graph mismatch.

Each mismatch or runner failure gets a fresh directory under
`materializer-differential-failures/` or `--failure-dir`. It contains the
exact input, both runners' stdout and stderr, and `run.json` with statuses
and replay commands pointing at the saved input. Mismatches include
`difference.diff`. A supplied reference is saved as `expected.json`.

## Bounded Hypothesis campaigns

Use host CPython 3.11 or newer in an isolated environment. The commands
below run the directed cases, comparator and generator tests, then a
100-example smoke campaign and four 250-example campaigns.

```sh
python3 -m venv build-materializer-python
python=build-materializer-python/bin/python
"$python" -m pip install -r tests/materializer_differential/requirements.txt
"$python" -m unittest discover -s tests/materializer_differential
"$python" tests/materializer_differential/campaign.py --examples 100 --seed 4200
for seed in 4201 4202 4203 4204; do
  "$python" tests/materializer_differential/campaign.py --examples 250 --seed "$seed" || break
done
```

The [generator](../../tests/materializer_differential/strategies.py) chooses
all block IDs before drawing targets, allowing loops, equal targets and
unreachable blocks. Each class gets four program registers and two distinct
scratch registers. The slot table has at most six eight-byte cells.
Header offsets run from 0 to 24, incoming parameters start at 32,
spills grow down from FP and outgoing arguments start at 0 relative to
the call-time SP. The generator bounds spills and outgoing arguments
to half the negative FP range each so their aligned areas fit together.
It can give both argument areas the same offset. It chooses
destinations by physical storage and operands by slot index. Incoming
reads constrain the type of that cell until the phase commits its writes.
Each arm inherits a private copy of the state after the common exit.

The default limits are five blocks, four body instructions per block,
three phases per transfer point and six assignments per phase. Adjust them
with `--max-blocks`, `--max-body`, `--max-phases` and `--max-assignments`.
Arbitrary sequences vary the phase count independently at each point.
Targeted cases exercise cycles, blocked loads, fan-out and swaps cancelled
across an exit and one arm. Other cases change slot types, mix classes
in a cycle, force opposing dependencies or copy between areas at
the same offset.

The [campaign](../../tests/materializer_differential/campaign.py) uses
Hypothesis reuse and generation phases with shrinking disabled. The
per-runner timeout still applies. Explicit seeds disable the example
database. For replay use the recorded versions, bounds, seed and generator
revision, or pass the preserved input directly to the comparator. Failures
add the campaign settings, comparison count and coverage so far to `run.json`.

### Recorded campaign results

**Version 2 results.** At `e6bd52e3`, after removal of the per-class
resolver, the C++ joint verifier accepted every generated output and
all 1,100 assembled graphs matched Lean exactly. All ten counters matched
the earlier run at `6bbc7159` for each seed. Both runners also matched
the hand-written results for all 13 directed fixtures, counted separately.

The run used CPython 3.15.2, Hypothesis 6.170.15 and the default limits
of five blocks, four body instructions per block, three phases per schedule
field and six assignments per phase. Seed 4200 contributed 100 comparisons and
each subsequent seed contributed 250.

The [campaign](../../tests/materializer_differential/campaign.py) counts a
feature at most once per successful comparison. Counts overlap and inputs
can repeat. Input features describe the phases before composition. Output
features describe the agreed graph, so a cancelled cycle can contribute
to input coverage without emitting a save.

| Counter | 4200 | 4201 | 4202 | 4203 | 4204 | Total |
|---|---:|---:|---:|---:|---:|---:|
| `slot_retyped` | 44 | 121 | 124 | 120 | 138 | 547 |
| `slot_alias` | 16 | 34 | 37 | 55 | 55 | 197 |
| `mixed_cycle` | 22 | 51 | 46 | 61 | 74 | 254 |
| `opposing_dependencies` | 23 | 88 | 68 | 90 | 104 | 373 |
| `mixed_scratch` | 22 | 39 | 37 | 48 | 36 | 182 |
| `cycle_save` | 48 | 171 | 128 | 162 | 166 | 675 |
| `helper` | 52 | 134 | 94 | 125 | 117 | 522 |
| `stack_copy` | 55 | 146 | 152 | 134 | 144 | 631 |
| `both_classes` | 58 | 185 | 165 | 156 | 165 | 729 |
| `cancelled_swap` | 42 | 90 | 51 | 76 | 87 | 346 |

| Counter | Evidence |
|---|---|
| `slot_retyped` | A write changes a known stack type, including one inferred from a read in that phase. |
| `slot_alias` | Now called `same_offset_distinct_areas`. One uninterrupted sequence uses distinct areas at the same offset. |
| `mixed_cycle` | A dependency cycle within one input phase contains multiple allocation types. |
| `opposing_dependencies` | A phase has cross-class read-before-write dependencies in each direction. A cycle is optional. |
| `mixed_scratch` | A copy writes a different class’s temporary between saving and consuming a value in one output sequence. |
| `cycle_save` | An emitted copy writes a saved register. |
| `helper` | The output contains a helper block. |
| `stack_copy` | The output contains a load or store. |
| `both_classes` | The output contains GPR and SIMD copies. |
| `cancelled_swap` | A single nonidentity exit swap repeats on an arm that has no helper. |

#### Historical version 1 results

Version 1 used `v` for SIMD, required distinct frame offsets and emitted
GPR copies before SIMD copies. The previous generator used the same bounds
and tool versions but fixed each slot’s class throughout a sequence.
All comparisons matched. The total excludes the smoke run.

| Seed | Comparisons | Cycle save | Helper | Stack copy | Cancelled swap | Both classes |
|---|---:|---:|---:|---:|---:|---:|
| 4200 (smoke) | 100 | 58 | 53 | 61 | 27 | 63 |
| 4201 | 250 | 189 | 135 | 164 | 72 | 189 |
| 4202 | 250 | 172 | 139 | 136 | 86 | 159 |
| 4203 | 250 | 164 | 113 | 158 | 80 | 170 |
| 4204 | 250 | 149 | 125 | 131 | 103 | 152 |
| 4201–4204 | 1000 | 674 | 512 | 589 | 341 | 670 |

## Input

Both arms of block 0 reach block 1. Only the true arm swaps registers.
The two phases before instruction 1 execute in order.

```json
{
  "version": 3,
  "scratch": {
    "gpr":  { "saved": 16, "temporary": 17 },
    "simd": { "saved": 30, "temporary": 31 }
  },
  "stack_slots": [
    { "kind": "spill_slot", "byte_offset": -56 },
    { "kind": "frame_header", "byte_offset": 16 }
  ],
  "blocks": [
    {
      "id": 0,
      "entry": [
        [["x0", "xstack0"], ["d0", "dstack1"]]
      ],
      "body": [
        { "id": 0, "before": [] },
        {
          "id": 1,
          "before": [
            [["x2", "x0"]],
            [["x3", "x2"]]
          ]
        }
      ],
      "terminator": {
        "kind": "conditional_branch",
        "id": 2,
        "before": [],
        "exit": [],
        "true": {
          "target": 1,
          "transfers": [
            [["x0", "x1"], ["x1", "x0"]]
          ]
        },
        "false": { "target": 1, "transfers": [] }
      }
    },
    {
      "id": 1,
      "entry": [],
      "body": [],
      "terminator": {
        "kind": "unconditional_branch",
        "id": 3,
        "before": [],
        "exit": [],
        "target": 2,
        "transfers": []
      }
    },
    {
      "id": 2,
      "entry": [],
      "body": [],
      "terminator": { "kind": "terminal", "id": 4, "before": [] }
    }
  ]
}
```

### Integer spelling

Write every integer field as plain decimal digits with no leading zeros
except `0` itself. Only a negative stack offset takes a minus sign.
Use `0` for zero and `3` for the version. Fractions, exponent notation and
negative zero are outside the shared format. The JSON parsers can disagree
on these spellings. For example, Lean accepts `-0` as an ID and `2e0` as the
version, while C++ rejects them.

### Locations and configuration

| Allocation type | Register | Stack | Saved | Temporary | Runners |
|---|---|---|---|---|---|
| GPR64Raw | `x3` | `xstack0` | `xsaved` | `xtemporary` | Lean and C++ |
| GPR64Tagged | `t3` | `tstack0` | `tsaved` | `ttemporary` | Lean only |
| SIMD64 | `d3` | `dstack0` | `dsaved` | `dtemporary` | Lean and C++ |
| GPR32Raw | `w3` | `wstack0` | `wsaved` | `wtemporary` | Lean only |
| SIMD128 | `q3` | `qstack0` | `qsaved` | `qtemporary` | Lean only |

Use lowercase names and unsigned decimal indices without leading zeros
except `0`. Register numbers are in 0–63, following [PhysicalRegister](../../src/jit/physical_register.h).
The `scratch` object requires `gpr` and `simd`, each with distinct `saved`
and `temporary` numbers. A role is output-only. All widths of a class
share the same register numbers and reservations. For example, `w3` and
`x3` interfere, while `x3` and `d3` are independent. A fixture cannot
name a reserved register as a program operand.

Stack indices select entries in the zero-based `stack_slots` array.
Each entry pairs a [kind](../../src/jit/physical_location.h)
(`incoming_parameter`, `frame_header`, `spill_slot` or `outgoing_call_argument`)
with a signed 32-bit `byte_offset` from that area's base. Require unique
`(kind, byte_offset)` pairs. Each stack access occupies a half-open byte range
within its area. Within one uninterrupted sequence all ranges in a given area
must be identical or disjoint. The output preserves the slot index.

The generator uses `frame_header` cells only as sources. The C++ runner
uses the production [Machine IR materializer](../../src/jit/cfg_materializer.cpp),
which treats any resolved store to a frame-header cell as a fatal compiler
error. The generic Lean transfer model permits writes to any stack area.

### Transfer sequences

Every `entry`, `before`, `exit` and `transfers` uses the same nesting.

| JSON | Meaning |
|---|---|
| `["x0", "x1"]` | Assignment, destination first |
| `[["x0", "x1"], ["x1", "x0"]]` | One parallel phase, here a swap |
| `[[["x0", "x1"]], [["x2", "x0"]]]` | Two phases in execution order |
| `[]` | Empty sequence when used at a transfer point |

Each assignment uses the same allocation type for both operands, including
stack-to-stack copies. A phase may mix types. Destinations must be unique
by storage, even across aliases and register widths. Repeated sources,
identity assignments and empty phases are legal.

Infer types over each [uninterrupted sequence](../../doc/jit-register-allocation-materialization.md#uninterrupted-transfer-sequences)
independently. Join `entry` to the first `before`, including the terminator’s
when the body is empty. Check each later `before` separately. Join `exit`
to each arm’s `transfers` independently, even when targets coincide.

1. Read every source from the incoming state. A first read of unknown
   storage establishes its type. All reads must agree with the current
   type, even if a later phase discards the result.
2. Apply all destination types simultaneously. A write may change the
   occupant’s type. A transfer cannot convert a value between types.

In [mixed_cycle.json](../../tests/materializer_differential/fixtures/mixed_cycle.json),
slots 0 and 1 both use offset 16, one in the header and one in the outgoing area. The entry load and
store are independent. The edge swaps slots 1 and 2 across register
classes, so it still needs a cycle save.

[Opposing dependencies](../../tests/materializer_differential/fixtures/opposing_dependencies.json)
isolates the acyclic case. A SIMD load must precede a GPR store at offset
−56, while a GPR load must precede a SIMD store at offset −64. Neither class
can run first in its entirety. The [expected graph](../../tests/materializer_differential/fixtures/opposing_dependencies.expected.json)
loads both values before either store and needs no cycle save.

### Blocks and terminators

Require integer `version` 3 and a nonempty array of blocks in source order. The first
is the normal entry. Block IDs and instruction IDs are unsigned 64-bit
integers in separate namespaces. The same bound applies to branch targets
and the source block ID in helper IDs. Each ID is unique within its
namespace across the fixture. Body and terminator instructions share one
namespace. All targets must resolve, including forward references and
self-edges.

Each block has `id`, `entry`, an ordered `body` of objects with `id` and
`before`, and one `terminator`. All terminators have `kind`, `id` and
`before`. The remaining fields depend on the kind.

| Kind | Additional input fields |
|---|---|
| `terminal` | None |
| `unconditional_branch` | `exit`, `target`, `transfers` |
| `conditional_branch` | `exit`, `true`, `false`. Each arm has `target` and `transfers`. |

For inputs using [canonical integer spelling](#integer-spelling), both
runners reject missing, unexpected or mistyped fields and violations of
the structural constraints above before lowering.

## Output

For the input above, composition redirects the read of `x2` to `x0`.
The true arm now targets a helper. The false arm still goes directly to 1.

```json
{
  "blocks": [
    {
      "id": 0,
      "body": [
        ["load", "x0", "xstack0"],
        ["load", "d0", "dstack1"],
        ["original", 0],
        ["mov", "x2", "x0"],
        ["mov", "x3", "x0"],
        ["original", 1]
      ],
      "terminator": {
        "kind": "conditional_branch",
        "id": 2,
        "true": [0, "true"],
        "false": 1
      }
    },
    {
      "id": 1,
      "body": [],
      "terminator": { "kind": "unconditional_branch", "id": 3, "target": 2 }
    },
    {
      "id": 2,
      "body": [],
      "terminator": { "kind": "terminal", "id": 4 }
    },
    {
      "id": [0, "true"],
      "body": [
        ["mov", "xsaved", "x0"],
        ["mov", "x0", "x1"],
        ["mov", "x1", "xsaved"]
      ],
      "terminator": { "kind": "unconditional_branch", "target": 1 }
    }
  ]
}
```

The result contains only `blocks`. Emit originals in input order, then
helpers in source order, true before false. Use the same identity syntax
for block IDs and targets. An original has its input ID. A helper has
`[source_id, arm]` with arm `"unconditional"`, `"true"` or `"false"`.
Only arms with surviving copies have helpers.

A block has `id`, a flat `body` and a `terminator`. Emit copies in one
resolver order across allocation types. Composition keeps the first
destination position and the last writer’s type and destination metadata.
Trace each source backwards by type and storage, at most once per phase.
Drop identities. Prefer ready register destinations, then stores from
registers, then stack-to-stack copies. Break ties by first position.

When all destinations are blocked, save the value read from the selected
destination using the reader’s type and access. In the
[mixed cycle result](../../tests/materializer_differential/fixtures/mixed_cycle.expected.json)
the helper loads `dsaved` from `dstack0`, uses `xtemporary` to copy
`xstack2` to `xstack1`, then stores `dsaved` to `dstack2`.

| Body item | Operand types |
|---|---|
| `["original", id]` | Original fixture instruction ID |
| `["mov", dst, src]` | Register, register |
| `["load", dst, src]` | Register, stack |
| `["store", dst, src]` | Stack, register |

Copy operands share an allocation type. Register operands may use scratch names.
Original terminators retain their kind and fixture instruction ID.
An unconditional branch has `target`, a conditional branch has `true`
and `false` targets, and a terminal has no targets. Helper terminators
are unconditional branches to originals and omit `id`.

## Producing comparable results

**Lean** [materializes and assembles](CloverJIT/MaterializerDifferential/Runner.lean)
each input block once. It uses the [CFG projections](CloverJIT/Assembly.lean)
`projectOriginal` and `projectHelper` to recover the original block and
any helpers. Scratch roles stay symbolic.

**C++** builds a real `MachineSSA` graph and records the correspondence
between fixture IDs and allocated IDs. Use one tagged parameter per block,
opaque constants for body instructions and the parameter for conditions,
returns and outgoing arguments. The [runner](../../tests/materializer_differential/runner.cpp)
derives the smallest managed frame covering all fixture slots. It passes
that layout and the typed schedule to [`materialize_cfg`](../../src/jit/cfg_materializer.h)
and retains the layout for serialization. The C++ runner requires aligned
eight-byte cells in the managed frame areas described above.

The [C++ projection](../../tests/materializer_differential/projection.cpp)
checks facts lost in serialization before accepting the result.

- Match rebuilt originals by source order. Determine which arms need
  helpers independently of observed targets. During validation, the
  [forward pass](../../tests/materializer_differential/verification.cpp)
  summarizes exit followed by each arm separately. Each phase reads all
  origins before updating any. An arm needs a helper exactly when its
  summary retains at least one changed origin. Pair those arms in
  assembly order with the remaining blocks. Require exact coverage and
  fresh, distinct block IDs. Translate **actual** targets through this map.
- Check retained parameter IDs and preserved branch conditions. Compare
  each rebuilt source edge's arguments with its original arm in order,
  including duplicates. Helpers have no parameters or outgoing arguments.
  Check reused instructions by ID. Require fresh IDs for copies, rebuilt
  branches and helper branches.
  Recover each rebuilt branch's fixture ID through the overlay and check
  it against the source terminator. Reject unresolved references.
- Decode actual copy opcodes and operands. Reverse scratch bindings by
  class and number. Unproject each FP-relative displacement with the input
  layout and find the fixture index by stack area and byte offset. Derive
  the stack class from the register operand. Reject unmapped locations.
  Never substitute expected operands or targets for observed ones.
- Stream the same operands through a fresh
  [joint verifier](../../tests/materializer_differential/verification.cpp)
  for each run before an original instruction or terminator and for each
  helper body. Check reads against the incoming values needed by changed
  destinations. At the end of each run, including empty runs, check final
  origins and the number of program writes. Scratch contents never carry
  across runs. Verify each helper against its predicted arm so incorrect
  routing remains visible in the serialized targets.

**Python** validates the shared result shape and compares the two parsed
results exactly. No ID renumbering, phase reconstruction or instruction
sorting is needed. Check directed examples against hand-written results
as well, so a shared error in both runners cannot pass those examples.
