# Materializer Differential Format v1

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Implemented |
| Scope | Allocated CFG fixtures and symbolic emission CFG results before layout |
| Owning layers | Lean and C++ validate fixtures and serialize results. C++ checks projection invariants. Python compares the two results. |
| Validated against | N/A |
| Supersedes | N/A |

> This document describes the historical v1 format. Both runners now use
> [version 2](../../doc/jit-register-allocation-materialization.md#aarch64-differential-notation).
> See the [shared fixtures](../../tests/materializer_differential/fixtures/)
> for current examples pending the full contract update in 5.5c.

Both runners read the same **input** file and write the same **output**
format. Input attaches parallel transfers to original instructions and
edges. Output lists the actual sequential instructions and helper blocks.
The comparator checks exact JSON structure, including array order. Object
member order and whitespace have no significance.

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
Use `--cpp` and `--lean` to select other executables.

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
mismatch against the unchanged Lean result.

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
scratch registers. Up to six slots have distinct signed frame offsets.
Slot classes bind on first use within each uninterrupted sequence. An arm
inherits the exit bindings and can independently assign any remaining slots.

The default limits are five blocks, four body instructions per block,
three phases per transfer point and six assignments per phase. Adjust them
with `--max-blocks`, `--max-body`, `--max-phases` and `--max-assignments`.
Arbitrary sequences vary the phase count independently at each point.
Targeted cases exercise cycles, blocked loads, fan-out and swaps cancelled
across an exit and one arm.

The [campaign](../../tests/materializer_differential/campaign.py) uses
Hypothesis reuse and generation phases with shrinking disabled. The
per-runner timeout still applies. Explicit seeds disable the example
database. For replay use the recorded versions, bounds, seed and generator
revision, or pass the preserved input directly to the comparator. Failures
add the campaign settings, comparison count and coverage so far to `run.json`.

Coverage counts successful comparisons with each observed feature. Each
fixture contributes at most once per column. Columns overlap. Cycle saves
write a `saved` register, helpers are emitted blocks with symbolic arm IDs,
stack copies are loads or stores, and both classes means the graph contains
both GPR and SIMD copies. Cancellation counts only a single nonidentity swap
at exit repeated on an arm without an emitted helper.

### Recorded campaign results

CPython 3.15.2 and Hypothesis 6.170.15 ran the commands above with default
bounds. All comparisons matched. The total excludes the smoke seed and
counts comparison calls, which can include repeated inputs.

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
  "version": 1,
  "scratch": {
    "gpr":  { "saved": 16, "temporary": 17 },
    "simd": { "saved": 30, "temporary": 31 }
  },
  "stack_slots": [
    { "kind": "spill_slot", "offset": -7 },
    { "kind": "local_or_temporary", "offset": -2 }
  ],
  "blocks": [
    {
      "id": 0,
      "entry": [
        [["x0", "xstack0"], ["v0", "vstack1"]]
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

### Locations and configuration

| Location | Meaning |
|---|---|
| `x3`, `v3` | GPR 3, SIMD register 3 |
| `xstack0`, `vstack0` | Slot 0 accessed as GPR or SIMD |
| `xsaved`, `xtemporary` | GPR scratch roles, output only |
| `vsaved`, `vtemporary` | SIMD scratch roles, output only |

Use lowercase names and unsigned decimal indices without leading zeros
except `0`. Register numbers are in 0–63, following [PhysicalRegister](../../src/jit/physical_register.h).
Each class reserves two distinct numbers. Neither may appear as a program
register of that class. Program register numbers pass through unchanged.

Stack indices select entries in the zero-based `stack_slots` array.
Each entry gives a [stack kind](../../src/jit/physical_location.h)
(`incoming_parameter`, `local_or_temporary`, `outgoing_call_argument` or
`spill_slot`) and a signed 32-bit frame offset. Require distinct offsets
across the fixture so the C++ runner can reverse the mapping unambiguously.
This restriction applies to fixtures only.

### Transfer sequences

Every `entry`, `before`, `exit` and `transfers` uses the same nesting.

| JSON | Meaning |
|---|---|
| `["x0", "x1"]` | Assignment, destination first |
| `[["x0", "x1"], ["x1", "x0"]]` | One parallel phase, here a swap |
| `[[["x0", "x1"]], [["x2", "x0"]]]` | Two phases in execution order |
| `[]` | Empty sequence when used at a transfer point |

Both operands must have the same class, including for stack-to-stack
copies. Within a phase all reads precede all writes. Destinations must be
unique. Repeated sources, identity assignments and empty phases are legal.
Preserve assignment order when partitioning by class.

A slot has one class within each [uninterrupted sequence](../../doc/jit-register-allocation-materialization.md#uninterrupted-transfer-sequences).
Check entry together with the first `before` (the terminator's for an
empty body), each subsequent `before` separately, and exit together with
each arm separately. Thus `xstack0` and `vstack0` can occur on opposite
arms if the common exit does not use slot 0.

### Blocks and terminators

Require version 1 and a nonempty array of blocks in source order. The first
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

Both runners reject malformed inputs before lowering, including missing,
unexpected or mistyped fields and violations of the constraints above.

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
        ["load", "v0", "vstack1"],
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

A block has `id`, a flat `body` and a `terminator`. At each position emit
GPR copies then SIMD copies. Preserve the resulting instruction order.

| Body item | Operand types |
|---|---|
| `["original", id]` | Original fixture instruction ID |
| `["mov", dst, src]` | Register, register |
| `["load", dst, src]` | Register, stack |
| `["store", dst, src]` | Stack, register |

Copy operands share a class. Register operands may use scratch names.
Original terminators retain their kind and fixture instruction ID.
An unconditional branch has `target`, a conditional branch has `true`
and `false` targets, and a terminal has no targets. Helper terminators
are unconditional branches to originals and omit `id`.

## Producing comparable results

**Lean** supplies the input blocks as a lookup to
[`transformCFG`](CloverJIT/Assembly.lean). Enumerate `lookupOriginal` and
all three `lookupHelper` arms per source. Emit only present helpers.

**C++** builds a real `MachineSSA` graph and records the correspondence
between fixture IDs and allocated IDs. Use one tagged parameter per block,
opaque constants for body instructions and the parameter for conditions,
returns and outgoing arguments. Resolve slots from the fixture and call
[`materialize_cfg`](../../src/jit/cfg_materializer.h). Serialize the
published `Machine` graph before layout.

The [C++ projection](../../tests/materializer_differential/projection.cpp)
checks facts lost in serialization before accepting the result.

- Match rebuilt originals by source order. Determine which arms need
  helpers independently of observed targets. For each arm, trace each
  written destination backwards through exit and arm phases, one lookup
  per phase. Any changed origin requires a helper. Pair those arms in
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
  class and number and stack bindings by kind and signed offset. Derive
  the stack class from the register operand. Reject unmapped locations.
  Never substitute expected operands or targets for observed ones.

**Python** validates the shared result shape and compares the two parsed
results exactly. No ID renumbering, phase reconstruction or instruction
sorting is needed. Check directed examples against hand-written results
as well, so a shared error in both runners cannot pass those examples.
