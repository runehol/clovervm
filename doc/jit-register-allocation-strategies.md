# JIT Register Allocation Strategies and Proofs

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Proof sketches only. The proposal builds on the C++ allocator and the Lean materializer. |
| Scope | Bundle packing, assignment strategies, termination, successful allocation and transfer derivation |
| Owning layers | The scanner produces ranges and connections. The backend establishes feasibility. Allocation assigns slices and publishes locations and transfers. Materialization lowers transfers. |
| Source baseline | C++ and Lean sources at `cd82278560c03097991dd05a06e6a2b8417a4da6` |

**The allocator takes a target and a `LiveRangeScan`. It returns an
occurrence map and a parallel transfer schedule, or reports failure.** The
proposed proof covers every [permitted strategy](#strategy-interface).

| Guarantee | Assumptions | Argument |
|---|---|---|
| Termination, including failure | [Well-formed input](#well-formed-allocation-problems) | [A split budget and four pending slice counters ordered lexicographically](#termination-independent-of-cost) |
| Successful allocation | Well-formed input and [backend feasibility](#backend-feasibility-contract) | [Every unassigned slice admits a step](#progress-for-any-unassigned-slice) |
| Correct output on success | Correct packing and a complete valid assignment for a well-formed scan | [Abstract value flow](#abstract-value-flow-on-the-final-partition) and [projection to assigned locations](#value-flow-in-assigned-locations) |

Correctness is relative to the scan. Every occurrence receives a legal
location, every use reads its defining value and every supplied edge
connection delivers its argument to its parameter. Separate proofs must
establish that the scan faithfully represents MachineSSA and that emitted
instructions respect the declared reads and writes.

## Allocation overview

The scanner resolves forwarding aliases and produces **live ranges**. Each
has one definition and one contiguous interval. Packing promotes every live
range to a **singleton bundle**, then optionally merges compatible bundles.
A packed bundle can contain several definitions and disjoint intervals.
Assignment starts with one **slice** per bundle. Each slice selects
consecutive occurrences by index and can receive or supply a value at its
endpoints.

The strategy selects an unassigned slice and returns a permitted step or
evidence that neither operation is legal for that slice. `Place` assigns a
location, evicting lower-ranked conflicts if necessary. `Split` replaces the
slice with two unassigned slices. A `blocked` decision ends allocation with
failure.

```text
MachineSSA + target constraints
        │  prepare operand timing and scan live ranges
        ▼
LiveRangeScan
        │  promote ranges, then merge compatible bundles
        ▼
immutable bundles                         PackingCorrect scan bundles
        │  create one unassigned slice per bundle
        ▼
valid partial assignment ◄──────┐          Valid bundles s
        │                       │
        ├── Place or Split ─────┘
        ├── blocked slice ─────────────────────► failure
        │
        ▼
complete assignment
        ├── occurrence locations ──────────────► emission
        └── parallel transfers ──► materializer ─► emission
```

[Packing](#packing-correctness) establishes `PackingCorrect` once.
[Initialization](#initial-state-after-packing) and [preservation](#preservation)
establish `Valid` for every iteration. The proof then separates into two
arguments.

- [Termination](#termination-independent-of-cost) bounds every run.
  [Progress](#progress-for-any-unassigned-slice) uses feasibility to rule
  out a blocked slice.
- [Properties of a valid partition](#properties-of-a-valid-partition)
  determine which definition supplies each use. Once all slices have
  locations, [publication](#publishing-the-result) can derive both outputs
  without replaying the allocation steps.

### A loop with a backedge

```text
entry(a):
    jump loop(a)

loop(i):
    j = add i, 1
    jump loop(j)
```

Suppose the add reads `i` Early, defines `j` Late and permits register
reuse. The last use of `i` ends where `j` starts. The three live ranges can
fit in one bundle. Assigning its initial slice to `x0` satisfies both edges
without a move.

| Slice assignments | Entry edge | Backedge |
|---|---|---|
| `{a, i, j} @ x0` | Identity | Identity |
| `{a, i} @ x0`, `{j} @ x1` | Identity | `x0 ← x1` |

In the second row, the allocator splits the initial slice before the
definition of `j`. The backedge still passes `j` to `i`, so it needs
`x0 ← x1`. The argument and parameter at index zero determine that
connection. Physical adjacency in the bundle says nothing about which value
crosses an edge.

## Preparing the allocation problem

### Immutable allocation input

The [scanner](../src/jit/live_range_scanner.cpp) returns live ranges and
connections. Occurrences belong to their live ranges. The proposed model
removes the separate occurrence table in today's
[`LiveRangeScan`](../src/jit/register_allocator_internal.h).

```lean
structure LiveRangeScan where
  liveRanges  : List LiveRange
  connections : List Connection

structure Problem where
  target : Target
  scan   : LiveRangeScan
```

The target supplies available locations, storage interference, reserved
scratch registers and spill storage. The remaining input consists of
[positions](#position-numbering), [occurrences](#live-ranges-from-scanning)
and [connections](#connections) carried by the scan.

The target derives the register class and copy width from
[`AllocationType`](../src/jit/allocation_type.h). For example, `GPR32` and
`GPR64` both use the GPR class but copy four and eight bytes respectively.
`SIMD64` and `SIMD128` use the SIMD class and copy eight and sixteen bytes.
Different widths of the same physical register still interfere. A type
conversion requires an instruction.

The [current publisher](../src/jit/allocation_publication.cpp) derives
`GPR64` or `SIMD64` from the register class. The proposed scanner supplies
the allocation type before packing so that the allocator can distinguish
widths within a class.

### Register eligibility

**Every occurrence requiring a register accepts either one fixed register or
all ABI-allocatable registers in its class, regardless of allocation
width.** The target supplies one set of distinct physical registers per
class. For example, `GPR32` and `GPR64` have the same `AnyRegister`
candidates. The ABI excludes reserved registers such as the x86-64 stack
pointer from that set.

**The target excludes materializer scratch registers from `ProgramStorage`
by construction.** It reserves two distinct physical registers per class,
one for saved values and one for temporary copies. No program location,
including a fixed location, can name either register at any access width.

**Register classes have disjoint physical storage.** The target must
guarantee that registers from different classes never interfere, including
fixed registers. This restriction applies to registers only. Values from
different classes can [reuse a spill slot](#spill-slot-frame-layout) of
the same size when their lifetimes are disjoint.

The strategy may prefer a callee-saved register for a value spanning a call.
The call's [clobbers](#clobbers) determine which registers the value can
occupy across the call. Neither preferences nor clobbers change the
candidate set of an `AnyRegister` occurrence.

### Position numbering

The scanner numbers block entry, each instruction including the terminator,
and block exit in consecutive pairs. Early is even, Late is the following
odd position, and Next is the next even position. Blocks occupy disjoint
ranges in this numbering.

For a block starting at zero with one body instruction and a branch, the
positions are as follows.

| Position pair | Role | Possible split transfer |
|---|---|---|
| 0, 1 | Block entry, parameter definitions at 1 | None |
| 2, 3 | Body instruction | Before the instruction at 2 |
| 4, 5 | Terminator | Before the terminator at 4 |
| 6, 7 | Block exit, edge argument uses at 6 | At exit at 6 |

Entry is even but cannot be selected by the [cut bounds](#linear-splits). A
value flowing from a parameter to an edge argument in this example can
transfer at 2, 4 or 6. If the body is empty, position 2 is the terminator's
Early boundary.

### Minimum coverage

The [coverage rules](../src/jit/allocation_problem.cpp) give each occurrence
a minimum interval. `E` is Early, `L` is Late and `N` is Next. Each interval
includes its start and excludes its end.

| Occurrence | Minimum coverage |
|---|---|
| Early use | `[E, L)` |
| Late use | `[E, N)` |
| Early definition or full temporary | `[E, N)` |
| Late definition, including a clobber | `[L, N)` |

A Late use needs its value available on entry to the instruction. There is
no insertion point between Early and Late. Two touching intervals may reuse
a register there, but the allocator cannot insert a copy there.

The scanner accounts for every use, including values observable at a side
exit. It orders occurrences by the start of minimum coverage, then by phase
(Early before Late), preserving operand order within a phase.

### Live ranges from scanning

Each live range contains exactly one definition followed by zero or more
uses in the same block. Its single contiguous interval starts at the
definition and extends through the minimum coverage of the definition and
all its uses, including any gaps between uses. The definition must supply
the value before the first using instruction. Each temporary or clobber has
its own range with no uses. Block parameters start new ranges, with edge
arguments supplying their values.

Each live range owns its occurrence list. Several `ProgramValueRef`s can
name the same value within a range when the scanner resolves a forwarding
alias.

```lean
structure Occurrence where
  position    : Position
  kind        : OccurrenceKind
  anchor      : OccurrenceAnchor
  requirement : LocationRequirement

structure LiveRange where
  allocationType : AllocationType
  occurrences    : List Occurrence
```

**Block membership is a scanner invariant.** The scanner guarantees that all
occurrences in a live range belong to one block. The allocator uses their
positions and the [cut bounds](#linear-splits) to keep every transfer cut
within that block. The range needs no `BlockId` field.

### Occurrence identity

The scanner gives every occurrence a unique
[`OccurrenceAnchor`](../src/jit/allocation_problem.h). The anchor identifies
an operand, result, temporary, clobber or edge argument by its role, owner
and applicable index. A block parameter uses its defining instruction's
result anchor. The anchor remains stable through promotion, merging,
splitting and publication.

`OccurrenceKind` explicitly describes the occurrence's role in value flow.
The scanner supplies it. The allocator uses the kind and position to
determine minimum coverage and reads the anchor only for identity. For
example, two uses of the same value in one instruction can share a position
while their operand indices give them distinct anchors.

### Connections

The scanner records two kinds of connection between stable occurrence
anchors. Both give [packing](#merging-bundles) an opportunity to merge the
bundles owning their endpoints. The proposed scanner output needs no
separate `bundle_affinities` list.

```lean
inductive Connection where
  | BlockEdge (edge : EdgeId) (argument parameter : OccurrenceAnchor)
  | SameAsInput (input result : OccurrenceAnchor)
```

- **`BlockEdge`** pairs an argument use at block exit with its successor
  parameter definition. The scanner supplies one pair per parameter index on
  every incoming edge. Repeated arguments have distinct use anchors. Two
  arms targeting the same block have distinct edge IDs.
- **`SameAsInput`** pairs the reused input with the result of a
  [destructive instruction](#destructive-inputs). This preserves the
  backend's choice of input after normalization to ordinary uses and
  definitions.

Merging and splitting preserve the anchors. Only `BlockEdge` contributes a
transfer to the
[edge schedule](#establishing-the-successors-entry-invariant). For
`SameAsInput`, the [emitter](#emitting-a-destructive-instruction) compares
the published locations and inserts a move when needed.

## Well-formed allocation problems

**`WellFormed target scan` depends only on the target and the scanned live
ranges and connections.** The allocator proof needs neither a `PositionMap`
nor the original control-flow graph.

```lean
structure WellFormedRange (target : Target) (r : LiveRange) : Prop where
  occurrences  : ValidDefinitionAndUses r
  positions    : ValidPositions r
  requirements : ValidRequirements target r

structure WellFormed (target : Target) (scan : LiveRangeScan) : Prop where
  ranges      : ∀ r ∈ scan.liveRanges, WellFormedRange target r
  anchors     : UniqueAnchors scan
  connections : ValidConnections scan
```

`WellFormedRange` checks one range in isolation. It has one definition
followed by zero or more uses in nondecreasing position order. Temporaries
and clobbers have no uses. For every use `U` of the definition `D`,
`Next(D) ≤ Early(U)`. Uses may share a position. The allocation type and
each individual location requirement must be valid for the target. Joint
satisfiability belongs to [feasibility](#backend-feasibility-contract).

Only two properties require the full scan.

- **Unique anchors.** Each occurrence anchor is unique across all ranges.
- **Valid connections.** Each [connection](#connections) resolves to
  occurrences with the required roles and timing. For both `BlockEdge` and
  `SameAsInput`, the live ranges `a` and `b` owning those occurrences must
  satisfy `a.allocationType = b.allocationType`. Their physical coverage may
  overlap. For each edge, argument uses share one exit position and map by
  index to distinct parameter definitions at one entry position. A
  `SameAsInput` pair names an Early use and a Late definition of the same
  instruction.

**The allocator satisfies every supplied edge connection. The scanner
supplies every required edge connection.** Checking completeness requires
the original graph and belongs to the
[scanner proof](#instruction-fidelity).

The scanner must also show that each range stays within one block and that
every even position allowed by the [cut bounds](#linear-splits) denotes a
real transfer boundary. [Publication](#transfer-placement) maps the chosen
positions back to those boundaries.

### Instruction fidelity

The scanner and target preparation must show that the scanned problem
faithfully represents MachineSSA. They account for every use and definition,
choose operand timings, record clobber definitions and connect edge
arguments to parameters. This includes values needed for recovery.

The scanner gives every **function-entry parameter** definition a
`FixedLocation` requirement naming the register or stack location where the
ABI supplies its value. The
[AArch64 backend](../src/jit/aarch64_allocation_constraints.cpp#L54)
determines that location for each parameter. Checking that it matches the
ABI is a scanner fidelity obligation. Ordinary block parameters can have
flexible locations because
[edge transfers](#establishing-the-successors-entry-invariant) deliver each
argument to its parameter's assigned location.

The backend must show that, for every legal assignment, the emitted sequence
implements the instruction using those locations and respects the declared
timings and write limits. This includes any
[move for a destructive input](#emitting-a-destructive-instruction).

These proofs connect the allocator theorem to actual instructions. For
example, an omitted clobber can leave the allocation problem feasible while
allowing the emitted code to destroy a live value. The allocator can protect
values only against the writes in its input.

## Normalizing instruction constraints

The backend chooses the instruction form and operand order before
allocation. For a two-address add, swapping the inputs changes which input
the result overwrites and which operand may come from memory. Normalize
these choices into independent location requirements and explicit
connections. The strategy cannot commute operands during assignment.

### Fixed locations

`FixedLocation(loc)` applies to both uses and definitions. A use reads its
value from `loc`. A definition produces its value there. For example, a
calling convention can require an Early argument in `x0` and a Late result
in `x0`. Each occurrence carries its own requirement.

The proposed scanner represents the
[current `FixedOperandCopy` requirement](../src/jit/allocation_constraints.h)
as `FixedLocation` on the use. It needs no separate `fixed_operand_copies`
list. A Late clobber of an argument register is a separate definition.

A call passing the same value in several registers has one occurrence per
argument. [Splitting between occurrences](#linear-splits) isolates
incompatible requirements. The final assignment determines which transfers
are needed. [Publication](#publishing-the-result) derives them in the
ordinary parallel set without a separate copy phase.

### Clobbers

The scanner represents each clobber of register `r` as a **Late definition
with `FixedLocation(r)` and no subsequent uses**. Its live range covers
`[L, N)`. This replaces the separate
[`ClobberReservation` list](../src/jit/register_allocator_internal.h) in the
current scanner output.

For example, a call may read `x1` Early and clobber it Late. The two
intervals touch, so the input can use `x1`. A Late input or a value live
across the call overlaps the definition and cannot occupy `x1`. If the call
already defines a result in a fixed register such as `x0` over the same
interval, that definition accounts for the write. The scanner omits the
duplicate clobber for that register.

Use the instruction and physical register to anchor each clobber. Its
location is known to the emitter. The definition produces an arbitrary
unused value and requires no emitted copy. Once isolated, it has the highest
rank as an unsplittable fixed-location slice.

### Forwarding guards

For `b = guard a`, MachineSSA keeps the name `b` so that uses relying on the
refined fact remain dependent on the guard. The guard leaves the bits of `a`
unchanged. During scanning, `b` must resolve to the live range of `a`, even
when the lifetimes of the two names overlap. Both names contribute uses to
the same definition. For example, `c = add a, b` after the guard contributes
two distinct uses to that range. This alias is resolved before packing and
requires no merge request or disjointness check.

The [current scanner](../src/jit/live_range_scanner.cpp) already shares the
range but adds a Late `ForwardingDef` occurrence. **Remove `ForwardingDef`
from the allocation occurrences.** Keep forwarding as instruction metadata
for the scanner. The normalized guard has these requirements.

| Role | Timing | Location requirement |
|---|---|---|
| Checked input | Early | `AnyRegister` |
| Each side-exit argument | Late | `AnyLocation` |
| Forwarded result | No occurrence | Aliases the input's live range |

If the exit also captures `a`, keep its Late use separate from the Early
check. The
[AArch64 constraints](../src/jit/aarch64_allocation_constraints.cpp) give
recovery its own timing even when the two operands name the same value. The
[tag check](../src/jit/aarch64_cfg_emitter.cpp) reads the input and uses a
scratch register without writing a result.

### Destructive inputs

For an instruction with one `SameAsInput` result, keep the reused input
**Early** and the result definition **Late**. Make every other input
**Late**. The backend records which input the instruction overwrites. The
assigner sees ordinary uses and definitions.

For a two-address `b = add a, c` that overwrites input zero, the three
occurrences have the following minimum coverage.

| Occurrence | Timing | Coverage |
|---|---|---|
| Reused input `a` | Early use | `[E, L)` |
| Other input `c` | Late use | `[E, N)` |
| Result `b` | Late definition | `[L, N)` |

If `a` dies at the add, its coverage ends where `b` begins.
[Try to merge their bundles during packing](#packing-live-ranges-into-bundles).
While they share a slice, they share a register. If `a` remains live, the
ranges overlap and the merge fails. A later split can also separate a merged
pair. Both cases use the ordinary split rules.

The [emitter](#emitting-a-destructive-instruction) uses the assigned
locations after the boundary transfers. If the registers differ, it copies
the reused input into the result register before the instruction. Keeping
`c` live through Late prevents the result register from aliasing `c`, so the
copy cannot overwrite the other input.

#### Emitting a destructive instruction

Suppose `a` arrives in `x0` and `c` in `x1`. The boundary transfers swap
them. The assigned input locations for `b = add a, c` are therefore `x1` and
`x0`. The result is assigned `x2`.

```text
Boundary transfers    { x1 ← x0, x0 ← x1 }
Emitter               mov x2, x1
                      add x2, x0
```

The emitter's move reads `x1` after the swap. Including it in the parallel
set would read the old `x1`, which holds `c`. If the result were assigned
`x1`, the emitter would omit the move and emit only `add x1, x0`.

## Backend feasibility contract

Two simultaneous independent register inputs can be well formed on a
one-register target. They still exceed its capacity. Feasibility adds the
joint requirements needed to rule out allocation failure.

**Establish `Feasible p` once, after normalization and before packing.** The
predicate depends only on the
[immutable input](#immutable-allocation-input). Every assignment step can
reuse the same feasibility proof.

```lean
structure Feasible (p : Problem) : Prop where
  fixed        : FixedRequirementsCompatible p
  capacity     : SufficientRegisterCapacity p
  entry        : EntryRequirementsCompatible p
  storage      : FreshSpillStorageAvailable p
```

For each supported instruction form and calling convention, check fixed
requirements and register capacity. Apply both checks at function entry as
well, accounting for the locations supplied by the ABI.

1. **Constraint compatibility.** The backend must never generate mutually
   incompatible constraints. Check fixed locations, physical aliases,
   clobber definitions and entry requirements at their declared times. A
   Late input fixed to a register clobbered Late fails this check even if
   every other register is free. Different fixed locations at successive
   uses are legal when a transfer can separate them.
2. **Occurrence capacity.** Count register requirements **at the same
   instruction position**. For each register class, check Early and Late
   separately, including parameter definitions at entry and argument uses at
   exit. A full interval counts at both positions and must keep one register
   throughout. After accounting for fixed demands, apply the
   [three capacity bounds](#local-feasibility-in-three-bounds). With two
   available registers, three independent Early inputs exceed capacity. Two
   Early-only inputs and one Late result fit when the result can reuse
   either input register.

The allocation model assumes an unbounded supply of
[spill slots in each size class](#placing-a-spilled-slice).

**Backend feasibility is independent of instruction scheduling.** For a
given instruction form, target and ABI, the timing and number of operands,
results, temporaries and clobbers determine the minimum register demand.
Scheduling can change live ranges, pressure and spill costs.

Count independent occurrences separately even when they name the same SSA
value. Count the reused input and result at their respective phases. The
proposed backend theorem lifts the local results for each supported calling
convention to every supported graph.

```lean
theorem aarch64_feasible (g : MachineSSA) (h : SupportedAArch64 g) :
    Feasible (prepareAArch64 g)
```

### Local feasibility in three bounds

Check each register class independently at each instruction. By
[register-class disjointness](#register-eligibility), only occupants of
that class can block its registers. Start both phases with the same
ABI-allocatable set. Check fixed demands for
conflicts first. Reserve their locations in the relevant phases, including
fixed demands still awaiting placement. Count each clobber once as a fixed
Late definition. Let `A` and `B` be the sets left available Early and Late
respectively.

After normalization, count each remaining register-required operand
occurrence separately, including repeated inputs and requirements already
assigned. Include register temporaries. Let `e` count Early-only intervals,
`l` Late-only intervals and `f` full intervals. Each flexible requirement
accepts any register in the class available for its duration. The
[two-address add](#destructive-inputs) with three flexible register
occurrences contributes `e = l = f = 1`. It fits two registers because the
reused input and result can share one.

```text
f + e ≤ |A|
f + l ≤ |B|
f     ≤ |A ∩ B|
```

These bounds are necessary for the independent demands in the backend
contract. Simultaneous demands must fit in distinct registers and a full
interval keeps one register throughout. For sufficiency, pick any `f`
distinct registers in the intersection. Remove them from both sets. The
first two bounds leave enough registers to assign each half independently.
The uniform candidate set also matters for progress. If one of three Early
inputs could use only `x0` or `x1`, two equal-ranked inputs already
occupying those registers could block it even with `x2` free. The target
contract excludes that restriction.

### Repeated inputs and register pressure

Consider an `mla` form with three Early register inputs and one independent
Late result. Both `mla(a, b, c)` and `mla(a, a, c)` contribute `e = 3` and
`l = 1`. The two occurrences of `a` may initially share a register.
Splitting between them can raise actual Early pressure from two registers to
three. The backend already allowed for all three.

### A call with no register free throughout

The call takes fixed Early arguments in `x1` and `x2`, clobbers `x1` and
defines its result in `x0` Late.

| Register | Early | Late |
|---|---|---|
| `x0` | Free | Result |
| `x1` | Argument | Clobber |
| `x2` | Argument | Free |

One additional value required in a register throughout the call gives
`f = 1` and `e = l = 0`. Both phase counts pass. But `A = {x0}` and
`B = {x2}` have empty intersection. There is no transfer point inside the
call. Adding a register free in both phases makes the case feasible. If the
value can instead stay on the stack throughout, it contributes nothing to
`f`.

### Register demand and live-through values

The [allocator tests](../tests/test_jit_register_allocator.cpp) distinguish
two cases that currently produce the same error.

- `RejectsRegisterPressureWithoutSplitting` supplies one register for two
  distinct simultaneous register inputs. This violates local feasibility.
- `RejectsSpillCarrierWithObservableCallOperand` needs the argument in a
  register Early and after the call. The call defines `x0` and clobbers
  `x1`. Preserving a stack copy while supplying a register operand would
  require support beyond the current carrier policy.

In the proposed model, keep the Early use in a register and split off the
continuation at the same boundary. It can occupy a fresh spill location
across the call. Only a mandatory full-instruction register requirement
contributes to `f`. Publication must still deliver the preserved value to
every later use, including recovery.

## Packing live ranges into bundles

Packing takes the live ranges and connections of a well-formed scan. Every
occurrence retains its [anchor](#occurrence-identity) for publication.

```lean
structure Bundle where
  allocationType : AllocationType
  occurrences    : List Occurrence
```

### Well-formed bundles

For a fixed target, **`WellFormedBundle b` means that `b` is a nonempty
sequence of well-formed live ranges with ordered, disjoint intervals.** Read
the flat occurrence list as groups of one definition followed by zero or
more uses. Each group has the bundle's allocation type and must satisfy
[`WellFormedRange target`](#well-formed-allocation-problems). Consecutive
groups must satisfy

```text
end(left) ≤ start(right)
```

This decomposition is determined by the definitions in the list. The
allocator needs no stored range boundaries or original range identities.
Every bundle contains at least one definition, so its occurrence list is
nonempty. A singleton bundle can still contain many uses.

If a use `U` precedes a definition `D` in the list, the interval containing
`U` ends after `Early(U)` and no later than the start of `D`. Hence
`Early(U) < Next(D)`, even when both belong to the same instruction.

### Promoting live ranges

Promote every [live range](#live-ranges-from-scanning) to a singleton bundle
before considering any merge requests. Preserve its allocation type, ordered
occurrences and coverage. A singleton contains one definition and all its
uses, including those through forwarding aliases. Promotion is
unconditional.

### Merging bundles

**Pack before splitting or assigning locations.** Process a finite sequence
of optional merge requests, skipping requests whose endpoints already belong
to the same bundle. Loop depth and expected copy cost can guide the order.

Two well-formed bundles can merge exactly when their allocation types are
identical and their physical coverage is disjoint. Their intervals need not
touch. Even unrelated ranges in different blocks can merge.

**Merge their sorted occurrence lists** using the
[scanner's ordering](#minimum-coverage). Preserve the order within each
list. Conflicting location requirements can stay together until the
assignment loop separates them.

Consider a use of `a` and a definition of `b` in the same instruction.

| Use of `a` | Definition of `b` | Minimum coverage of `a` | Minimum coverage of `b` | Can merge at this instruction? |
|---|---|---|---|---|
| Early | Early | `[E, L)` | `[E, N)` | No |
| Early | Late | `[E, L)` | `[L, N)` | Yes, if `a` dies at this use |
| Late | Early | `[E, N)` | `[E, N)` | No |
| Late | Late | `[E, N)` | `[L, N)` | No |

Only the Early use and Late definition can touch without overlapping. Their
order is already fixed. The merge still checks the complete coverage of both
bundles.

**[Connections](#connections) guide packing and play no part in merge
legality.** For either kind of connection, the strategy can request a merge
of the current bundles owning the two anchors. A
[valid connection](#well-formed-allocation-problems) guarantees identical
allocation types. Promotion and every subsequent merge preserve that type,
so for two distinct bundles connected this way, packing only needs to check
that their physical coverage is disjoint. A successful merge expresses a
preference for sharing a location. The assigner can separate the pair later
by splitting its slice.

### Packing correctness

**`PackingCorrect scan bundles` relates the scan to the immutable result of
packing.** Establish it once, before creating the initial assignment.

- Every scanned occurrence appears at exactly one bundle index, with no
  extra occurrences. Its anchor, kind, position and requirement are
  unchanged. Its bundle has the allocation type of its live range.
- Each definition retains exactly its uses in order.
- Every resulting bundle satisfies
  [`WellFormedBundle`](#well-formed-bundles).

The scanner supplies disjoint occurrence sets, one per live range.
[Promotion](#promoting-live-ranges) preserves each definition–use group and
its contiguous interval. By the [merge rule](#merging-bundles), no
occurrence from the other bundle can fall inside that interval. The sorted
merge can interleave whole groups while keeping each definition with exactly
its original uses.

Promotion gives a nonempty sequence of one well-formed range. Merging two
such sequences preserves nonemptiness and the common allocation type. The
intervals remain ordered and disjoint, including any gaps. Induction over
accepted merges establishes `PackingCorrect scan bundles`.

## A valid partial assignment

```lean
structure Slice where
  beginIdx : Nat
  endIdx   : Nat
  incoming : Option SplitPoint
  outgoing : Option SplitPoint
  location : Option Location

structure Assignment (bundles : Array Bundle) where
  slices : Fin bundles.size → List Slice
```

### Ownership after packing

**Packed bundles are immutable in both Lean and C++.** After the final
merge, freeze each bundle's occurrence list. Assignment and publication use
occurrence anchors and bundle indices, so they can discard the original live
range identities.

In Lean, `Place` and `Split` return a new `Assignment bundles` over the same
array. Only the assignment changes, so the original packing proof continues
to apply.

In C++, the assigner borrows the packed bundles by const reference. The
assignment owns all mutable state for that run, including the slice lists,
assigned locations, cached slice requirements, register and spill slot
occupancy, and worklist. Separate runs can share the packed bundles while
keeping their assignments independent.

### Slice indices and split points

A **bundle slice** selects the half-open index range `[beginIdx, endIdx)` in
its bundle's immutable list. An index is local to the packed bundle. Merging
can change an occurrence's index while preserving its anchor. Once packing
ends, the indices are stable. The three arguments of `call(a, a, a)` have
distinct anchors and indices even though they share a program position.

A **transfer boundary** is an even numerical position allowed by the
[cut bounds](#linear-splits). A **split point** pairs a bundle with such a
boundary. It becomes active when a cut connects slices there.

- `incoming = P` identifies a **destination slice** that receives the value
  at `P`.
- `outgoing = P` identifies the **source slice** that supplies the value at
  `P`.

### Slice grammar

Read the incoming field, the selected occurrences and the outgoing field in
that order. The following grammar describes the complete structural
invariant of one slice.

```text
Slice = Incoming Outgoing
      | (Incoming Use+ | Def Use*) (Def Use*)* Outgoing?
```

`Incoming` and `Outgoing` denote present endpoints. Only `Def` and `Use`
occupy occurrence indices. The first alternative is an
[empty slice](#empty-slices) carrying a value between two split points. The
second requires at least one occurrence. Each group starts one interval.
Only the final group can supply an outgoing transfer.

The [state invariants](#state-invariants) also constrain timing and how
endpoints connect across slices.

### Slice location requirements

Each [occurrence](#live-ranges-from-scanning) carries its canonical location
requirement, either `AnyLocation`, `AnyRegister` or
[`FixedLocation`](#fixed-locations). The proposed scanner output needs no
separate `fixed_constraints` list.

A slice accepts the intersection of its occurrences' requirements within the
bundle's allocation type. The implementation can cache this summary when it
creates the slice. Start with `AnyLocation` and scan the slice's occurrences
once.

| Summary | Locations accepted |
|---|---|
| `AnyLocation` | Every location suitable for the allocation type |
| `AnyRegister` | All ABI-allocatable registers of the required class |
| `FixedLocation(loc)` | Only `loc` |
| `Incompatible` | None |

An empty slice keeps `AnyLocation`. A fixed register satisfies `AnyRegister`
exactly when it belongs to the class's ABI-allocatable set. A fixed stack
location combined with `AnyRegister`, or two distinct fixed locations,
yields `Incompatible`. Such a slice can remain unassigned until it is split.

For every candidate location, the cached summary must satisfy

```text
accepts(summary(slice), loc) ↔
  ∀ occurrence ∈ slice.occurrences, accepts(occurrence.requirement, loc)
```

Here `slice.occurrences` denotes the selected index range in the bundle.
Compute the summary for the initial slice after packing and for each child
when splitting. Placement and eviction leave the occurrences unchanged, so
the cache remains valid. Interference with other slices is checked
separately at placement time.

### Physical coverage

Scan the selected occurrences in order, applying the
[minimum coverage rules](#minimum-coverage).

1. If the slice has an incoming point, start an interval there. Otherwise
   its first occurrence must be a definition.
2. Each definition starts a new interval with its minimum coverage. Keep the
   previous interval at its existing extent. For each use, extend the
   current interval as needed to cover the use.
3. If the slice has an outgoing point, extend the final interval at least to
   that point. Take the union of the intervals, keeping gaps.

An empty index range with incoming `P` and outgoing `Q` covers `[P, Q)`. A
single Early use received at `E` covers `[E, L)`. A source slice retaining
that use still covers it even when its outgoing point is `E`.

### Storage interference and slice conflicts

Reuse the materializer's target-supplied
[`Interference` predicate](../proofs/jit/CloverJIT/Transfer.lean). It
compares storage identities. The allocator adds the time at which each slice
occupies its storage.

```text
conflicts(a, b) =
    overlaps(coverage(a), coverage(b)) ∧ interferes(storage(a), storage(b))
```

Before [frame layout](#spill-slot-frame-layout), use the target predicate
for registers and fixed stack extents. Register accesses of different widths
still name the same underlying register. Extend the predicate to spill slots
by comparing slot IDs. An ID includes its size class and index. A spill slot
never interferes with a register or fixed stack extent. After layout, use
the target predicate on physical storage throughout.

### Adjacency and ordering

Keep both endpoint fields on each slice so that
[physical coverage](#physical-coverage) and [cut bounds](#linear-splits) can
be computed locally.

**Adjacency.** The first slice has no incoming point and the last has no
outgoing point. Each neighboring pair must match one row below.

| Left slice | Right slice | Meaning |
|---|---|---|
| Outgoing `P` | Incoming `P` | The left slice supplies the first destination |
| Incoming `P` and no outgoing point | Incoming `P` | Both slices receive from the same source |
| No outgoing point | No incoming point | The right slice starts with an independent definition |

**Ordering.** Read the slices of one bundle in order. Within each slice,
read its incoming point, selected occurrences and outgoing point, skipping
absent endpoints. The following numbers must be nondecreasing throughout
that sequence.

| Element | Position used for ordering |
|---|---|
| Incoming `P` | `P` |
| Use `U` | `Early(U)` |
| Definition `D` | `Next(D)` |
| Outgoing `P` | `P` |

These are the bounds on a transfer cut. A definition contributes `Next(D)`
because that is when its value can first be transferred. Its physical
occupancy still starts at its declared Early or Late position.

When both endpoints are present, the incoming point must strictly precede
the outgoing point. Equal positions are allowed across adjacent slices, as
in [repeated call arguments](#repeated-call-arguments).

**Between two incoming references to `P`, every element has position `P`.**
The earlier destination cannot be empty, since an empty slice must end at a
later point. It therefore starts with a use `U` at `Early(U) = P`. By
[bundle well-formedness](#well-formed-bundles), any later definition `D` has
`Next(D) > P`. Thus no definition can intervene.

### State invariants

**`Valid bundles s` relates the immutable bundles to the current assignment
`s`**, including unassigned slices. The following sketches leave the fixed
target implicit in location and interference checks.

1. For each bundle `b`, `s.slices b` partitions its occurrence list in
   order. The first index is zero, adjacent indices meet and the final index
   is the list length. Each slice satisfies `beginIdx ≤ endIdx`.
2. Each slice satisfies the [slice grammar](#slice-grammar). Its endpoints
   name even positions in its own bundle. [Ordering](#adjacency-and-ordering)
   constrains their timing and requires strict order when both are present.
3. Each assigned slice satisfies its location requirements and target
   restrictions.
4. Distinct assigned slices must be
   [conflict-free](#storage-interference-and-slice-conflicts). Apply the
   same check to temporaries, clobbers and spill storage, including when
   both slices belong to the same bundle.
5. Each bundle satisfies [adjacency and ordering](#adjacency-and-ordering).

Two uses in one unassigned slice can require different fixed registers. The
slice is valid but cannot be placed as a unit. The current
[constraint splitter](../src/jit/location_constraint_splitter.cpp) handles
this before assignment. The proposed loop handles it with the same `Split`
operation used to relieve register pressure.

### Initial state after packing

For a bundle `b` with `n` occurrences, initialize `s.slices b` with one
unassigned slice `[0, n)` and no endpoints.
[`WellFormedBundle b`](#well-formed-bundles) gives `n > 0` and disjoint
definition–use groups satisfying the slice grammar. Within a group,
`WellFormedRange` gives `Next(D) ≤ Early(U)` and orders the uses. Between
groups, disjoint coverage puts the next definition after the preceding
group's occurrences. Thus ordering holds, and there are no neighboring
slices or assigned locations to check. This establishes `Valid bundles s`.

## Properties of a valid partition

Fix a [correct packing](#packing-correctness) and a
[valid assignment](#state-invariants) over its immutable bundles.
The following facts apply even when some slices are unassigned. They follow
from the partition itself, so neither the allocation loop nor publication
needs to remember how the slices were created.

### The distinct-occurrence invariant

[Packing correctness](#packing-correctness) gives each scanned occurrence
exactly one bundle and one index within it.
[Assignment validity](#state-invariants) gives each index exactly one owning
slice. Thus distinct slices containing one occurrence each account for
distinct demands in the original scan.

### Derived properties of a slice

The [assignment representation](#a-valid-partial-assignment) indexes each
slice list by its owning bundle. This determines the bundle and allocation
type of every slice in that list.

The [slice grammar](#slice-grammar) gives each physical interval exactly one
event that initializes it, either a definition or an incoming transfer. Only
the first interval can receive an incoming transfer and only the last can
supply an outgoing transfer.

**Intervals within a slice are pairwise disjoint.** Consider consecutive
intervals `A` and `B` in the slice and their corresponding definition–use
groups `G` and `H` in the [well-formed bundle](#well-formed-bundles). Since
`A` is not last, no outgoing point can extend its end. Since `B` is not
first, it starts at the definition of `H`. Thus

```text
end(A) ≤ end(G) ≤ start(H) = start(B)
```

The middle inequality comes from `WellFormedBundle`. This argument applies
to every consecutive pair, so internal non-overlap follows directly for any
valid partition. Distinct slices can still overlap after a split.

### Finding the source slice

Fix an active point `P` in one bundle. Every outgoing `P` is immediately
followed by an incoming `P`. The first slice receiving at `P` has a
predecessor. It cannot share an incoming point with that predecessor, so
adjacency requires the predecessor to supply `P`.

**All destinations at `P` are consecutive.** By
[ordering](#adjacency-and-ordering), no definition can occur between two
incoming references to `P`. Every intervening slice must therefore have an
incoming point, and its position must also be `P`.

Within this run, no destination can also supply `P` because its endpoints
would be equal. A second source would have to precede another run, which we
have excluded. This proves source uniqueness for the
[split budget](#bounding-splits-per-bundle) and lets the
[publication scan](#reconstructing-split-transfers-in-one-pass) read one
source for the entire run.

### The definition supplying a use

For a bundle `b` and an occurrence boundary `k`, define `origin(b, k)` as
the index of the last definition strictly before `k`, or `none` if there is
no such definition. This is a proof function on the immutable occurrence
list. It needs no stored live range identities.

Packing preserves each definition and its uses as a group. Thus a use at
index `k` has a defined origin, and advancing past that use leaves the
origin unchanged. Advancing past a definition at `k` sets the origin to `k`.

### Bounding a split point by its definition and use

For any active point `P` in bundle `b`, let `A` be its source slice and
`k = A.endIdx`. **The occurrence at index `k` exists and is a use.**
The end index is exclusive. The last occurrence inside a nonempty `A`
is at `k − 1` and may be a definition.

```text
A    [0, 1)                  [def a]    outgoing P
B    [1, 1)    incoming P    []         outgoing Q
C    [1, 2)    incoming Q    [use a]
```

By [adjacency](#adjacency-and-ordering), the next slice receives at `P`
and starts at index `k`. If it is empty, it must supply a later point
and the next slice still starts at `k`. The list is finite and its last
slice cannot have an outgoing point, so this chain reaches a nonempty
slice. The [slice grammar](#slice-grammar) requires that slice to begin
with a use `U`.

Since `U` is a use, `origin(b, k)` names its definition `D`. In the
ordered sequence, `D` precedes the outgoing `P` and `U` follows it. Hence

```text
Next(D) ≤ P ≤ Early(U)
```

This bound holds for every valid partition, independently of split history.

### Split transfers preserve the supplying definition

Fix a split point `P` in bundle `b`. Let `A` be its
[unique source](#finding-the-source-slice) and `B` any destination. Prove
that both endpoints refer to the same definition.

```text
A.outgoing = some P  and  B.incoming = some P
    ⟹ origin(b, A.endIdx) = origin(b, B.beginIdx)
```

The [bound on the source index](#bounding-a-split-point-by-its-definition-and-use)
ensures the left side names a definition. For the first destination, the
indices coincide by the partition invariant. All further destinations at
`P` are consecutive. By
[adjacency and ordering](#adjacency-and-ordering), no definition intervenes
between their incoming references. Advancing across those uses preserves the
origin, so the same equality holds for every destination.

In the [repeated call argument example](#repeated-call-arguments), the
origins at indices 1, 2 and 3 all name the definition at index 0. An empty
slice preserves its origin from its incoming to its outgoing point because
its two indices coincide.

## Assignment steps

The [C++ assigner](../src/jit/register_assigner.cpp) probes locations,
identifies conflicts and requeues work. The proposed model permits two
operations on an unassigned slice.

| Step | Required evidence | Effect |
|---|---|---|
| `Place(sl, location)` | The location satisfies all requirements of `sl`, respects target restrictions and has only strictly lower-ranked conflicts. A spill slot must have no conflicts | Unassign exactly those occupants and assign `sl` to the location in one step |
| `Split(sl, cut)` | The index and any required transfer point satisfy the [cut rules](#linear-splits) | Replace `sl` with an unassigned prefix and suffix in the same bundle |

`Place` evicts all conflicting slices and assigns the selected slice
atomically. A separate eviction step could repeatedly undo and restore the
same assignment.

### Spill eligibility

A slice can use a spill slot if every occurrence in the slice permits
arbitrary spill storage. The split points impose no register requirements.
In particular, a slice with an empty index range can always use a fresh
spill location.

| Requirement | Permits a fresh spill location |
|---|---|
| `AnyLocation` | Yes |
| `AnyRegister` | No |
| `FixedLocation(loc)` | No. Placement must use `loc` itself. |

A fixed frame slot does not permit arbitrary spill storage just because both
are in memory. Preparation must express any recovery restrictions in the
occurrence requirements.

### Placing a spilled slice

**`Place` assigns a spill slot ID directly.** The model provides an
unbounded supply of slots per size class. The bundle's allocation type
determines which class to use. Each class has a fixed slot size and an
alignment sufficient for all its eligible types.

| Slot size | Eligible allocation types |
|---|---|
| 4 bytes | `GPR32` |
| 8 bytes | `GPR64`, `SIMD64` |
| 16 bytes | `SIMD128` |

Use the same interference check as for a register. A slot is available if
the slice's [physical coverage](#physical-coverage) is disjoint from the
occupied intervals of that slot. Check all intervals, preserving gaps.
Touching intervals are disjoint. Bundle membership plays no role.

The strategy can reuse an available slot or choose a fresh ID in the same
class. `Place` records the ID and adds the slice's intervals to the slot's
occupancy. A spill placement never evicts another slice. Creating a fresh
slot is part of `Place`, so the strategy need only consider the finite set
of existing slots and one fresh candidate.

Only [frame layout](#spill-slot-frame-layout) is deferred.

### Linear splits

Choose an index `k` in a slice `[i, j)`, allowing `i ≤ k ≤ j`. Replace that
slice in the assignment with two unassigned slices `[i, k)` and `[k, j)`, in
that order. All other slices keep their indices and assignments.

**Between independent values.** If `i < k < j` and occurrence `k` is a
definition, cut without a transfer. The left slice keeps the parent's
incoming point and the right keeps its outgoing point. The two new inner
endpoints are absent. This includes separating a reused input from its
result. The [emitter](#emitting-a-destructive-instruction) still handles any
necessary move.

**Within one value.** Choose an even position `R` satisfying both bounds.
Read one lower bound and one upper bound from the cut's neighbors. At an
outer index, use the corresponding endpoint. If that endpoint is absent, the
cut there is illegal.

| Side | Neighbor | Required bound |
|---|---|---|
| Left | Definition `D` at index `k − 1` | `Next(D) ≤ R` |
| Left | Use `U` at index `k − 1` | `Early(U) ≤ R` |
| Left | `k = i`, incoming `P` | `P < R` |
| Right | Use `U` at index `k` | `R ≤ Early(U)` |
| Right | `k = j`, outgoing `Q` | `R < Q` |

`Early(U)` is instruction entry even for a Late use, or
[block exit](#splitting-after-the-terminator) for an edge argument.
`Next(D)` is the first boundary after the defining instruction. For a block
parameter, `Next(D)` is the
[Early boundary of the first instruction](#transfer-placement), which may be
the terminator. No transfer executes between Early and Late.

The allocator checks only parity and the two bounds. A cut separating
independent values needs no transfer, even across blocks. The
[placement proof](#transfer-placement) recovers the enclosing definition
and use from the resulting partition, so the allocator needs no
`block_ranges` table.

### Updating split points

For a transfer cut, the left child keeps the parent's incoming point and the
right child receives `R`. The other two fields follow from whether the
parent already refers to `R`. A dash means absent.

| Parent at `R` | Left outgoing | Right outgoing |
|---|---|---|
| Neither endpoint | `R` | Parent's outgoing |
| Incoming at `R` | Absent | Parent's outgoing |
| Outgoing at `R` | `R` | Absent |

When the parent receives at `R`, both children receive from the existing
source. When the parent supplies `R`, the left child becomes the source and
the right child becomes another destination. The two cases cannot coincide
because a slice's [endpoint positions](#adjacency-and-ordering) strictly
increase when both are present.

### Constant-time splittability

For a valid slice, compute `n = endIdx − beginIdx`. Let `P` and `Q` denote
its incoming and outgoing points when present. The
[slice grammar](#slice-grammar) guarantees both endpoints for an empty slice
and an incoming point for a single use. A single definition has no incoming
point.

| Occurrences | A legal split exists exactly when | One legal cut |
|---|---|---|
| At least two | Always | Before the second occurrence |
| None | `Q − P > 2` | At the next even position after `P` |
| One definition `D` | `Q` exists and `Next(D) < Q` | After the definition at `Next(D)` |
| One use `U` | `P < Early(U)` or `Q` exists | At `Early(U)`, before the use if `P < Early(U)`, otherwise after it |

**Every interior occurrence index permits a legal split.** Fix a slice
`[i, j)` and any index `k` with `i < k < j`. Inspect occurrence `k`, the
first occurrence of the right child.

- **Definition.** Cut before the independent definition without a transfer.
- **Use `U`.** Choose `R = Early(U)`. By
  [ordering](#adjacency-and-ordering), the position of occurrence `k − 1` is
  at most `R`. This satisfies the [lower bound](#linear-splits), and the
  upper bound holds by equality.

Both children contain an occurrence, so neither outer endpoint restriction
applies. Every slice with at least two occurrences has an interior index.

With no interior index, the [cut bounds](#linear-splits) leave only the
endpoints to check. An empty slice needs an even position strictly between
its endpoints. A definition permits a cut at `Next(D)` exactly when
an outgoing point lies strictly later. If `P < Early(U)`, a cut before
the use at `Early(U)` satisfies both bounds. For a use with
`P = Early(U)`, a cut before it is impossible. If `Q` exists, then `P < Q`,
so a cut after the use can reuse `P`. This includes a
[Late use at minimum coverage](#splitting-a-late-use-at-minimum-coverage).

The test needs at most one occurrence lookup and no coverage scan. With
constant-time indexing into the packed occurrence array in C++, compute and
cache the [eviction rank](#eviction-ranks) when creating the initial slice
and each child of a split. Placement and eviction leave the indices,
endpoints and immutable occurrences unchanged, so the rank stays valid.

### Corollary of the splittability predicate

**Every nonempty unsplittable slice has exactly one occurrence and
minimum physical coverage.** Negate the
[constant-time splittability predicate](#constant-time-splittability).
Two or more occurrences always permit a cut. For the sole remaining
occurrence, consider its kind.

- **Definition `D`.** The [slice grammar](#slice-grammar) excludes an
  incoming point. An outgoing point, if present, must be at least
  `Next(D)` by [ordering](#adjacency-and-ordering). A later point would
  permit a cut, so the only possible outgoing point is `Next(D)`, the
  end of the definition's minimum interval.
- **Use `U`.** Ordering gives `P ≤ Early(U)`. An earlier incoming point
  or any outgoing point would permit a cut. The slice therefore starts
  at `Early(U)` and ends with the use's minimum interval.

A block parameter acts as a Late definition at entry. Its minimum runs from
Late at entry to the first instruction's Early boundary. An edge argument
acts as an Early use at [block exit](#splitting-after-the-terminator) and
covers `[Early(exit), Late(exit))`. The successor parameter is a separate
definition connected by the edge.

### Eviction ranks

Structural rank determines which evictions are legal. Spill weights guide
the choice among legal steps and can change after every decision. The ranks,
from highest to lowest, are as follows.

1. Unsplittable slices requiring a fixed location.
2. Unsplittable flexible register requirements covering both phases.
3. Unsplittable flexible register requirements covering one phase.
4. Slices that can split or use arbitrary spill storage.

A splittable slice stays in the lowest rank even if one occurrence requires
a fixed register. Use the
[constant-time splittability test](#constant-time-splittability) to check
whether a legal cut remains, since a
[Late use at minimum coverage](#splitting-a-late-use-at-minimum-coverage)
can still split. A register preference or a change in spill cost never
changes a rank.

Consider one instruction with two registers and three distinct requirements.

| Requirement | Coverage | Partial assignment | Feasible assignment |
|---|---|---|---|
| Input | `[E, L)` | `x0` | `x0` |
| Result | `[L, N)` | `x1` | `x0` |
| Temporary | `[E, N)` | Unassigned | `x1` |

Assume all three require a register, the result may reuse the input, and all
three slices are unsplittable. The partial assignment is valid. The
temporary has no free register. Equal ranks would prevent eviction, and no
interval can be split.

To reach the last column, place the temporary in `x1`, evicting the result.
The result can then reuse `x0` after the input's Early use.

## Split examples

The index determines which occurrences stay together. A transfer point
determines when the value is copied. The two choices can vary independently
within the [cut bounds](#linear-splits).

### Repeated call arguments

Pack `a`'s definition and the three arguments of `call(a, a, a)` at indices
0 through 3. Cut at indices 1, 2 and 3, all at point `P`. The first cut
establishes A as the source. Each subsequent cut shares the incoming
reference. No occurrence moves or changes index.

| Slice | Indices | Occurrence | Incoming | Outgoing |
|---|---|---|---|---|
| A | `[0, 1)` | Define `a` | — | `P` |
| B | `[1, 2)` | Operand 0 | `P` | — |
| C | `[2, 3)` | Operand 1 | `P` | — |
| D | `[3, 4)` | Operand 2 | `P` | — |

### Separating uses at one instruction

Consider an addition whose overflow exit must restore the old value of `a`
to both the accumulator and interpreter register `r1`.

```text
b = AddSMIWithSideExit(a, c)
    side_exit(accumulator = a, r1 = a)
```

The [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp) writes `b` with
`adds` before branching on overflow. The add reads its inputs Early. The
result definition and
[side-exit uses](../src/jit/aarch64_allocation_constraints.cpp) are Late, so
recovery must still be able to read `a` after the write. The two interpreter
slots are distinct recovery destinations. They can read the same physical
source.

| Occurrence of `a` | Timing | Requirement |
|---|---|---|
| Arithmetic input | Early | `AnyRegister` |
| Accumulator recovery | Late | `AnyLocation` |
| `r1` recovery | Late | `AnyLocation` |

There are two legal cuts in this occurrence order. **Both transfers execute
before the add**, including the cut between the two Late uses.

- **Early to Late.** Keep the arithmetic input on the left and both recovery
  uses on the right. For example, store `a` to its spill slot before the
  add. The add can then overwrite the input register with `b`, and the exit
  can recover both slots from the saved copy.
- **Late to Late.** Keep the input and accumulator recovery on the left and
  put `r1` recovery on the right. Both slices must hold `a` through Late.
  This cut buys nothing here because both recovery uses accept the same
  location. Different fixed locations would make the cut necessary.

The second cut is legal even when the strategy would avoid it. If both
cuts are made, the new slices read the same incoming `a` in
[one parallel set](#one-parallel-transfer-set-per-point).

### Empty slices

Two cuts at the same index but different points `P < Q` isolate a slice with
no occurrences. It carries the value between those points. It may use a
register or spill storage. A further cut at the same index requires
`P < R < Q`.

```text
                    Indices   Incoming   Outgoing
Before              [k, k)       P          Q

After, left         [k, k)       P          R
After, right        [k, k)       R          Q
```

The children can use different registers. If the points are consecutive in
transfer order, no further cut exists.

### Isolating an Early use

To isolate one Early use at index `i` between points `P < E` and
`Q > L`, cut first at `i`, then at `i + 1`, both at `E`.

```text
                 Indices      Incoming   Outgoing
Before           [i, i+1)        P          Q

After, prefix    [i, i)          P          E
Early use        [i, i+1)        E          —
Suffix           [i+1, i+1)      E          Q
```

The middle slice covers exactly `[E, L)`. Both destinations receive the
value from the prefix.

### Splitting a Late use at minimum coverage

An unsplittable nonempty slice has minimum coverage. The converse can fail.
Compare two possible assignments. Suppose `a` arrives in `x1`, a Late use
requires `x0`, and the next instruction needs `a` in `x1` again. A single
slice for the Late use already covers exactly `[E, N)`.

```text
Without a split
B    x0    incoming E    [Late use a]    outgoing N

With a split before assignment
B₁   x0    incoming E    [Late use a]    —
B₂   x1    incoming E    []              outgoing N
```

Cutting after the use permits `E ≤ R < N`. Choosing `R = E` reuses the
incoming point, so both children read directly from the same source. Both
cover `[E, N)`. If `x1` is free throughout the instruction, the empty slice
can keep the original value there.

| Boundary | Before splitting | After removing identity transfers from the split schedule |
|---|---|---|
| `E` | `x0 ← x1` | `x0 ← x1` |
| `N` | `x1 ← x0` | No move |

The strategy can trade one extra occupied register during the instruction
for one fewer move at the next boundary.

### Values that survive an instruction

An Early use retained by the left slice needs its register throughout
`[E, L)`, even when the right slice receives the same value at `E`.

For example, suppose `b = add a, c` reads `a` in `x0` Early and writes `b`
in `x0` Late. The next instruction, `d = mul a, b`, still needs `a`. Split
`a` before the add and retain the add's use on the left.

```text
                            add                mul
                            E        L         N
Left occupies x0   [─────────────────)
Right occupies x1           [─────────────────────────)
Result b in x0                       [────────────────)
                            ↑
                       x1 ← x0
```

The add reads `a` from the left slice and the multiply from the right.
Ordinary interference rules exclude assigning both children to `x0` during
Early. A further split before the multiply would let the continuation use a
spill slot until the reload. When no use is retained, the children can touch
without overlapping and an identity transfer can disappear.

## Allocation strategy

The allocator needs a selector for each of four decisions.

| Decision | What the strategy selects |
|---|---|
| Packing | Which [merge requests](#merging-bundles) to try and in what order |
| Slice | Which unassigned slice to consider next |
| Placement | Whether to place the slice and which legal location to use, including any evictions |
| Split | If splitting, which occurrence index and, when required, which transfer point to use |

Packing finishes before assignment begins. During assignment, `select`
chooses the slice and `choose` decides between legal placements and splits.
The selection heuristics, priorities and cost model remain open. The
[termination proof](#termination-independent-of-cost) uses structural
eviction ranks and permits heuristic weights to change after every step.

### Strategy interface

```lean
inductive Decision (bundles : Array Bundle) (s : Assignment bundles)
    (sl : SliceId) where
  | step (action : PermittedStep bundles s sl)
  | blocked (proof : ¬ Nonempty (PermittedStep bundles s sl))

structure Strategy (bundles : Array Bundle) where
  select : (s : Assignment bundles) → Valid bundles s →
    Unfinished s → {sl // Unassigned s sl}
  choose : (s : Assignment bundles) → Valid bundles s → (sl : SliceId) →
    Unassigned s sl → Decision bundles s sl
```

The allocator supplies the same proof of `Valid bundles s` to `select`
and `choose`. [Initialization](#initial-state-after-packing) establishes
it for the first iteration. [Preservation](#preservation) establishes it
for the next assignment after each permitted step.

The strategy selects any unassigned slice and returns a decision in finite
time. Its search supplies either a legal `Place` or `Split`, or evidence
that every placement and split for that slice is impossible. Exhausting the
preferred candidates alone cannot justify `blocked`. The allocator needs no
separate search to establish that a step exists before calling `choose`.

The strategy may use optional cost data, such as block frequencies, without
adding those data to `WellFormed`.

### Choosing a split point

**The strategy can search the same legality relation in either direction.**

- **Constraint-driven splits start inside the slice.** Two consecutive uses
  require different fixed registers. Even with every other slice unassigned,
  no single location satisfies both. Start with the occurrence cut between
  them and ask which transfer points are legal.
- **Pressure-driven splits respond to other slices.** The slice may fit a
  register in isolation, but another slice occupies it over part of its
  coverage. Start with a transfer point near the overlap and ask which
  occurrence cuts are legal there.

One split can resolve both conflicts. Suppose a slice needs `x0` at its
first use and `x1` at its last. Between those uses another slice starts
occupying `x0`. If `x1` is free for the suffix, cutting just before the
overlap satisfies both fixed uses without evicting the other slice.
Deferring the cut lets the strategy use the assignments already made when
choosing among legal boundaries.

A legal cut can leave the immediate conflict unresolved. A selector could
use loop depth and block and edge weights to estimate how often each
transfer runs. A loop header can have a cold entry edge and a hot backedge.

For a value carried unchanged around a loop, suppose the loop parameter
and backedge argument share a spill slot `S`. With the outer ranges in separate
slices, the entry and exit edges can use different registers.

```text
                 before loop       loop        after loop
Location             x0              S             x1
Edge transfer                     S ← x0          x1 ← S
```

Reloading into `x1` costs the same as reloading into `x0` here. Keeping the
two outer portions in one slice would force the same register on both sides
and could cause an eviction after the loop. If an edge bypasses the loop,
its `BlockEdge` connections can still favor matching registers.

The choice of cut affects cost. Every legal cut consumes one unit of the
same [split budget](#bounding-splits-per-bundle).

## Preservation

Starting from the [initial assignment](#initial-state-after-packing), each
permitted step must preserve [`Valid`](#state-invariants), even on
infeasible input.

```lean
theorem preservation (bundles : Array Bundle) (s : Assignment bundles)
    (wf : ∀ b ∈ bundles, WellFormedBundle b)
    (sl : SliceId) (valid : Valid bundles s)
    (step : PermittedStep bundles s sl) :
    Valid bundles (applyStep s step)
```

[Packing correctness](#packing-correctness) supplies `wf` once. The input
and output assignments share the same immutable bundle array, so every step
can reuse it. Preservation needs no scan or live range identities.

`Place` leaves the partition and endpoints unchanged. The selected location
meets the slice's requirements and every conflicting occupant loses its
assignment in the same step. A spill slot is either fresh or already free
over the required intervals.

**Preservation for `Split` is entirely structural.** The parent and both
children are unassigned. Every assigned slice keeps its location and
coverage, so location legality and non-interference are unchanged. The
proof checks only the index partition, slice grammar, endpoint timing,
adjacency and ordering. A later `Place` checks conflicts using the selected
child's own coverage.

### Preserving the partition

Replacing `[i, j)` by `[i, k)` and `[k, j)` preserves the partition even
when one or both index ranges are empty. Every occurrence index still
belongs to exactly one slice.

### Endpoint compatibility

A cut before an independent definition preserves the event that initializes
each interval. Both children are nonempty and the right child starts with
that definition.

A transfer cut divides one interval. The left part keeps its initialization.
The incoming transfer at `R` initializes the right part, even when the cut
reuses an existing point. All later definitions still start their own
intervals. The endpoint bounds also cover the cases with no occurrences on
one side.

- At `k = i`, the left child is empty. The strict lower bound requires an
  incoming `P < R`, so its endpoints are `P` and `R`.
- At `k = j`, the right child is empty. The strict upper bound requires an
  outgoing `Q > R`, so its endpoints are `R` and `Q`.

For an empty parent both checks apply. Both children remain valid. The
[repeated-point rules](#updating-split-points) cannot remove a required
endpoint from an empty child because the corresponding inequality is strict.

### Preserving adjacency and ordering

Suppose a split replaces `A` with `B` and `C`.

```text
Before    X | A     | Y
After     X | B | C | Y
```

**Ordering.** A cut before an independent definition leaves the sequence
unchanged. For a transfer cut, the [bounds](#linear-splits) place `R`
between the neighboring positions. The
[endpoint updates](#updating-split-points) insert only copies of `R` or move
an existing `R` across occurrences with that same position. If `R` equals
the parent's incoming point, `B` has no outgoing point. If it equals the
outgoing point, `C` has no outgoing point. Thus neither child can have two
equal endpoints.

**Adjacency.** Only three pairs can change.

- **`X | B`.** `B` inherits the incoming field of `A`. This also preserves
  the first-slice rule when `X` is absent.
- **`B | C`.** A cut before a definition leaves both inner endpoints absent.
  A new point or a reused outgoing point gives `B` outgoing `R` and `C`
  incoming `R`. Reusing an incoming point gives both children incoming `R`
  and leaves `B` without an outgoing point.
- **`C | Y`.** If `A` supplied `Y` at `P`, then `C` either inherits outgoing
  `P` or, for a cut reusing that point, joins `Y` as another destination of
  `B`. If `Y` starts with a definition or is absent, `A` had no outgoing
  point and neither does `C`. The remaining case is a shared incoming point.

For that last case, suppose `A` and `Y` both receive at `P` and `A` has no
outgoing point. By [ordering](#adjacency-and-ordering), `A` contains only
uses with `Early(U) = P`. The strict left endpoint bound excludes a cut
before the first use. The missing outgoing point excludes a cut after the
last use. The only possible cut is between uses at `P`. Both children
receive at `P`, so `C | Y` still shares the incoming point.

## Termination independent of cost

Packing processes a finite sequence of merge requests. During assignment,
eviction can undo placements, but no step can undo a split.

### Bounding splits per bundle

Fix a bundle `b`. Let `O(b)` be its immutable occurrence count, `T(b)` the
number of even positions from zero through its greatest occurrence position
and `S(b)` its current slice count. Each active point is even and
[bounded by a use](#bounding-a-split-point-by-its-definition-and-use)
in the bundle, so all such points lie in this finite set.

Classify slices by their index ranges.

1. Nonempty slices contain distinct
   [occurrence indices](#the-distinct-occurrence-invariant). There are at
   most `O(b)` such slices.
2. Each empty slice has an outgoing point. A point has only
   [one source slice](#finding-the-source-slice) per bundle, so there are at
   most `T(b)` empty slices.

```text
S(b) ≤ O(b) + T(b)
budget(b) = O(b) + T(b) − S(b)
```

The bound uses only occurrences and transfer points. Different bundles may
each have a source at the same boundary, so count them separately.

### Global termination measure

Compare five natural numbers lexicographically, smaller first. The first is
the sum of the [remaining split budgets](#bounding-splits-per-bundle). The
other four count unassigned slices by [eviction rank](#eviction-ranks),
highest rank first.

```text
(remainingSplitBudget, pendingFixed, pendingFull, pendingHalf, pendingFlexible)
```

Each slice counts toward exactly one rank while unassigned. In particular,
`pendingFlexible` includes every splittable slice, even one with a fixed
requirement, and every unsplittable slice that permits arbitrary spill
storage.

- `Split` increases `S(b)` by one. The total remaining budget falls by one
  regardless of how the four counters change.
- `Place` leaves the budget and all ranks unchanged. The selected slice's
  counter falls by one. Every evicted slice has strictly lower rank, so only
  counters to the right can increase.

For example, placing one full-instruction requirement can evict an Early and
a Late requirement from the same register.

```text
Before    (12, 0, 1, 0, 3)
After     (12, 0, 0, 2, 3)
```

The first difference is the decrease in `pendingFull`. Lexicographic order
on this fixed tuple of natural numbers is well founded, so every run ends
regardless of worklist order or cost estimates. A `blocked` decision ends
the run immediately and requires no decrease in the measure.

## Progress for any unassigned slice

**Every unassigned slice in any valid partial assignment is placeable or
splittable**, given a correct packing of a well-formed, feasible problem.

```lean
theorem progress (p : Problem) (bundles : Array Bundle)
    (s : Assignment bundles) (sl : SliceId)
    (wf : WellFormed p.target p.scan) (feasible : Feasible p)
    (packed : PackingCorrect p.scan bundles)
    (valid : Valid bundles s)
    (pending : Unassigned s sl) :
    Placeable bundles s sl ∨ Splittable bundles s sl
```

The implicit target is `p.target`. The proof uses `Valid bundles s` to
reason about the current partition and its assigned locations.
`PackingCorrect` connects the slices' occurrences to the demands counted
by `Feasible p`. The argument is independent of prior allocation decisions.

A slice may admit both operations. The strategy can split a placeable slice
to avoid evicting hot occupants. To prove progress, assume the selected
slice admits no legal split and show that it can be placed.

### Placing an unsplittable slice

By the [corollary](#corollary-of-the-splittability-predicate), each
nonempty unsplittable slice occupies the minimum interval of its sole
occurrence. The
[distinct-occurrence invariant](#the-distinct-occurrence-invariant) maps
different such slices to different demands counted by
[backend feasibility](#local-feasibility-in-three-bounds). This includes
both the selected slice and each non-evictable blocker.

#### Case 1 — Spillable slices

Suppose every occurrence permits arbitrary spill storage. Even if every
existing slot in the required size class conflicts, `Place` can assign a
fresh slot in that class without eviction. This also covers an empty slice.

For example, the
[two Late recovery uses](#separating-uses-at-one-instruction) of `a` may
overlap after splitting. The accumulator and `r1` can each recover from a
separate spill location. A fixed stack requirement belongs to the
fixed-location case instead.

#### Case 2 — Fixed locations

**Only an unsplittable fixed-location slice gets the highest rank.** Its sole
candidate is the location required by its occurrence. Consider conflicts
over the slice's minimum physical coverage.

Another unsplittable fixed slice requiring the same storage at the same time
would contradict backend feasibility. This includes a clobber and a Late
input fixed to the same register. Every remaining conflict has strictly
lower rank, so `Place` can evict all conflicting occupants and assign the
required location in one step.

For example, slice A needs `x0` at instruction 1 and remains assigned to it
through instruction 3. An unsplittable slice B needs `x0` at instruction 2.
If A is splittable, B can evict A. When the strategy reconsiders A, it can
split off the portion that needs `x0` at instruction 1. Giving A the highest
rank would let its extended occupancy block B even though the fixed
requirements never overlap.

The same argument applies to fixed stack locations and function entry
parameters. The backend must account for physical aliases and check
simultaneous requirements at entry as well as inside instructions.

#### Case 3 — Flexible register requirements

Let `M` be the phases occupied by the sole occurrence of the selected
unsplittable slice.
Fix its instruction and register class. Let `candidates(M)` contain the
registers available in every phase of `M` after reserving fixed demands,
including clobbers. Let `demand(M)` count flexible register occurrences
whose minimum coverage contains every phase of `M`.

| Phases `M` | `candidates(M)` | `demand(M)` |
|---|---|---|
| Early | `A` | `f + e` |
| Late | `B` | `f + l` |
| Early and Late | `A ∩ B` | `f` |

The [three capacity bounds](#local-feasibility-in-three-bounds) give
`demand(M) ≤ |candidates(M)|`. By [register eligibility](#register-eligibility),
the selected occurrence accepts every candidate.

**Every non-evictable blocker on a candidate covers all of `M`.** Fixed
demands have already been excluded. Splittable and freely spillable slices
have lower [rank](#eviction-ranks). A remaining blocker must overlap the
selected occurrence, which suffices when `M` contains one phase. When `M`
contains both phases, a blocker covering only one has lower rank and can
be evicted.

By the [distinct-occurrence invariant](#the-distinct-occurrence-invariant),
each blocker contributes a different occurrence to `demand(M)`. The
selected occurrence already contributes one. Each blocker occupies one
physical register, so at most `demand(M) − 1` candidates are blocked.
On a remaining candidate, `Place` can evict every conflict in one step,
even when separate Early and Late slices occupy the same register.

### Successful allocation

The three placement cases exhaust the unsplittable slices. On well-formed,
feasible input, progress gives a permitted step for whichever pending slice
the strategy selects. This contradicts the evidence required by
[`Decision.blocked`](#strategy-interface). Preservation lets us apply
progress again after every step. Termination therefore leaves only a
complete valid assignment. No fairness assumption or particular split
heuristic is needed.

## Abstract value flow on the final partition

We can now set aside the strategy. For any correct packing and valid
partition, the [origin of a use](#the-definition-supplying-a-use) identifies
its scanned definition. [Every split transfer](#split-transfers-preserve-the-supplying-definition)
carries that same origin. To show that a use receives the right value, we
also need to account for repeated executions of its definition.

Give each slice its own abstract storage. Follow the events in
execution order. For each execution of a definition, give the scan and the
owning slice the same value. For a block parameter this is the value
supplied on entry.

- A definition establishes the value of the new origin.
- A split point copies the source's value to every destination in parallel.
  Source and destination agree on the supplying definition.
- A use reads that value and leaves it unchanged.

The [slice grammar](#slice-grammar) starts each interval with a definition
or an incoming transfer. An incoming transfer always has a source earlier in
slice order. Following sources backwards therefore reaches a definition,
even through empty slices. The [timing rules](#adjacency-and-ordering)
ensure the value is available before each transfer or use. A source
retaining a use at `P` can still read the value after the parallel copy.

This proves agreement for each execution of the scanned occurrences.
[Projection](#value-flow-in-assigned-locations) must preserve those reads in
physical storage. Across blocks, the
[edge argument](#establishing-the-successors-entry-invariant) supplies the
value for the next execution of the parameter definition.

## Publishing the result

**Publication reads the immutable bundles, the final assignment and the
supplied connections to derive two logical outputs.**

1. The **occurrence map** `location : OccurrenceAnchor → Location` gives the
   assigned locations of instruction inputs, results, temporaries, clobbers,
   side-exit arguments, edge arguments and block parameters. The emitter
   needs no lookup for an implicit clobber.
2. The **parallel transfer schedule** gives the materializer the transfers
   at each numerical split boundary and on each supplied edge.

Publication borrows the
[packed bundles and completed assignment](#ownership-after-packing)
read-only. Neither output retains references into either input, so the
allocator can release both once publication finishes.

Deriving both outputs once replaces incremental remapping during
[splitting](../src/jit/bundle_splitter.cpp).

- **Occurrences.** Visit each assigned slice and record its location under
  each occurrence’s anchor. Unique anchors and the
  [distinct-occurrence invariant](#the-distinct-occurrence-invariant) ensure
  that each anchor receives exactly one entry. For
  [destructive inputs](#destructive-inputs), the emitter compares the
  separate entries for the Early input and Late result.
- **Splits.** Copy from the source slice of each point to all slices with
  that incoming point.
- **Edges.** For every supplied `BlockEdge edge argument parameter`, add
  `location(parameter) ← location(argument)` to the parallel set for `edge`.
  Repeated arguments contribute separate pairs.

Each transfer preserves its allocation type. Split endpoints share a bundle.
Edge endpoints may belong to different bundles, but
[connection validity](#well-formed-allocation-problems) guarantees identical
allocation types. Either endpoint determines the copy width and register
class, including for stack-to-stack transfers.

For both split points and edges, first derive the full set of transfers.
Resolve the assigned slot IDs in both outputs using the same
[frame layout](#spill-slot-frame-layout). Then eliminate identity transfers
and omit empty sets from the schedule.

### A forwarded definition across two splits

The `ForwardedDefinitionAcrossTwoSplits`
[regression test](../tests/test_jit_register_allocator.cpp) illustrates why
the schedule and the occurrence lookup need a joint theorem.

```text
a = parameter      x0
                   x1 ← x0
b = guard a        x1
                   x0 ← x1
return b           x0
```

Today's [lookup](../src/jit/allocation_publication.h) defaults to the
published result of the named definition `b`, so this test needs an override
to `x0`. With [scanner aliases](#forwarding-guards), the guard looks up its
input operand anchor and gets `x1`. The return looks up its own operand
anchor and gets `x0`. Neither lookup requires a result occurrence or a map
entry for `b`.

### Reconstructing split transfers in one pass

Visit each bundle separately, scanning its slices in order. For each slice,
inspect its two optional references.

1. For an incoming point, add a transfer from its recorded source to this
   slice's assigned location. Keep the source for later destinations.
2. For an outgoing point, record this slice's assigned location as the
   source for that point.

The [destinations of a point are consecutive](#finding-the-source-slice),
so the scan needs only the most recent source in each bundle. Process the
incoming reference first. An empty slice can receive at one point and
immediately become the recorded source for the next.

### One parallel transfer set per point

Combine the transfers from all bundles at the same block-local boundary into
**one parallel set**. Every source reads the incoming state. All writes take
effect together.

In the [repeated call argument example](#repeated-call-arguments), assign A
to `x1` and B, C and D to `x0`, `x1` and `x2` respectively. All three
destinations read the incoming `x1`.

| Occurrence | Destination | Transfer |
|---|---|---|
| Operand 0 | `x0` | `x0 ← x1` |
| Operand 1 | `x1` | Identity |
| Operand 2 | `x2` | `x2 ← x1` |

```text
before call    { x0 ← x1, x2 ← x1 }
```

Operand order determines where the allocator can cut. It creates no
execution order. Connecting consecutive slices instead would introduce
`x1 ← x0` alongside `x0 ← x1`. That swap would give operand 1 the old
contents of `x0`. Using the common source slice avoids that cycle.

Suppose a call needs `a` in `x1` and the allocator spills `a` from `x2`
across the call. The
[current publication path](jit-register-allocation-materialization.md#publishing-transfers-after-assignment)
first stores `x2` and then reads the new slot for the fixed copy. Both
destinations can read `x2` directly.

```text
before call    { stack[0] ← x2, x1 ← x2 }
```

## From assigned locations to physical storage

The publication proof first fixes storage identities, then uses
non-interference to show that each parallel set has unique destinations.
This makes the set a valid input to the parallel transfer semantics.

### Spill-slot frame layout

Map each slot ID used by the final assignment to an aligned byte extent of
its size class. Give distinct IDs disjoint extents outside the fixed frame
regions. The set of assigned IDs is finite, so layout can place each slot
once, padding for alignment as needed. All slices assigned the same ID use
the same offset. **Every spill and reload accesses one whole slot.**

**Frame layout preserves and reflects interference.** For every pair of
storage identities used by the assignment, show

```text
interferes_after(layout(a), layout(b)) ↔ interferes_before(a, b)
```

- Registers and fixed stack extents are unchanged.
- Two spill IDs map to overlapping extents exactly when the IDs are equal.
  Equal IDs map to the same whole slot.
- A spill extent lies outside every fixed stack region and cannot alias a
  register.

Layout also leaves [physical coverage](#physical-coverage) unchanged, so the
[slice conflict check](#storage-interference-and-slice-conflicts) gives the
same answer before and after layout. The resulting whole cells satisfy
[storage compatibility](#storage-compatibility) together with the fixed
cells supplied by the backend.

A slot is reserved only during the intervals of the slices assigned to it.
The allocator makes no assumption about its contents in the gaps. When a
value returns to the slot after a register slice, derive the store from the
register as usual.

Multiple destinations at the same split point already share one source. If
the source occupies `S`, the parallel set `{ x0 ← S, x1 ← S }` reads it
twice at that boundary. Neither read extends the source's coverage.
Destinations that spill need distinct slots because they overlap at the
boundary.

Slices with disjoint coverage can reuse a whole slot. For example, at a
shared boundary a reload can read a `SIMD64` value before a store replaces
it with a `GPR64` value in the same parallel phase. The
[current C++ allocator](../src/jit/register_assigner.cpp) still gives
touching intervals separate slots.

### Projecting stack locations

The allocator and occurrence map retain the
[stack location kind](../src/jit/physical_location.h) for emission,
diagnostics and printing. The proposed frame layout assigns disjoint sets of
signed frame offsets to incoming parameters, locals and temporaries,
outgoing call arguments and spill slots. For any two valid stack locations
in the same frame,

```text
a.kind ≠ b.kind → a.frameOffset ≠ b.frameOffset
```

Once [frame layout](#spill-slot-frame-layout) supplies offsets, project a
stack access to its [physical byte extent](../src/jit/transfer_storage.h).
The current frame offset counts eight-byte units. Multiply it by eight to
get the starting byte offset. The allocation type supplies the access width.
The stack kind remains available for printing and plays no part in storage
identity.

**Every stack location, including a fixed location, denotes a whole cell.
Distinct cells have disjoint physical extents.** The backend provides fixed
cells and frame layout places spill cells outside them. Each access must
cover its cell exactly, even if the cell is reused at another point in the
program.

For example, GPR64 and SIMD64 accesses can share the cell `[0, 8)` at
different times. A SIMD128 access to `[0, 16)` would require a different
cell overlapping the first. The layout excludes this combination even when
the accesses occur in separate sequences.

This strengthens the
[current frame layout contract](jit-register-allocation-materialization.md#shared-frame-layout).
The [allocator tests](../tests/test_jit_register_allocator.cpp) deliberately
alias an incoming parameter and an outgoing argument at offset `4`. That
synthetic layout falls outside the proposed contract.

### Destination uniqueness

The materializer's
[`ParallelTransfer` type](../proofs/jit/CloverJIT/Transfer.lean) requires
distinct destinations within each parallel set. In both cases the
destination slices overlap, so [non-interference](#state-invariants) gives
them distinct, non-aliasing locations.

- **Split transfers.** Each destination slice contributes once through its
  single incoming point. Its first interval starts at the transfer boundary
  `P` and covers `P`. A nonempty slice retains the value through its first
  use. An empty slice covers `[P, Q)` with `P < Q`. This holds across all
  bundles contributing to the same boundary.
- **Edge transfers.** The supplied connections for one edge name distinct
  parameter definitions. They all cover the same entry interval, so they
  must belong to distinct slices. Repeated arguments may repeat a source.
  Different edges may write the same parameter locations because each edge
  has its own parallel set.

Removing identity transfers preserves destination uniqueness. A transfer
`x ← x` leaves `x` unchanged because no other transfer in the set writes to
`x`.

## Value flow in assigned locations

### Physical occupancy and value availability

The publication proof must show that projecting the
[abstract slice execution](#abstract-value-flow-on-the-final-partition) onto
the occurrence map and parallel transfer schedule preserves every read.

[Physical coverage](#physical-coverage) reserves a location. A use also
requires that the location already hold the value. **Every use must follow
the definition or incoming transfer that supplies its interval in execution
order.** A transfer at the using instruction's Early boundary precedes both
Early and Late reads. A definition in that instruction cannot supply either
read.

Consider each value-carrying interval `I = [a, b)` of slice `s` separately.
The [event that initializes the interval](#derived-properties-of-a-slice)
determines when its value becomes available. Temporaries and clobbers
constrain occupancy without supplying a value to a later use.

### Transfer preservation over an arbitrary value domain

Let `V` be any type. Give each slice abstract storage and each physical
storage identity a value in the same domain. Write `storage(s)` for the
storage identity of the location assigned to slice `s`.

```text
abstract : SliceId → V
physical : Storage → V

agrees(s) := physical[storage(s)] = abstract[s]
```

At a block-local transfer boundary `P`, require agreement on each side of
the parallel transfers according to when the value is available.

```text
Immediately before the parallel transfers
    a < P ≤ b                              → agrees(s)

Immediately after the parallel transfers
    a ≤ P < b  and  (a < P or I starts with an incoming transfer)
                                           → agrees(s)
```

The before condition includes a source ending exactly at `P`. The after
condition covers two cases.

- **Continuing interval** (`a < P < b`). Agreement already held before the
  transfer. Every destination occupies its location at `P`, so
  non-interference protects the continuing value from all writes.
- **Receiving interval** (`a = P`). The source reaches `P` from the left.
  The parallel transfer reads its pre-transfer value and writes it to the
  destination in both executions. If the source ends at `P` and the
  locations coincide, agreement holds without a move.

An Early definition starting at `P` already reserves its location, but the
instruction has yet to produce its value. The after condition therefore
makes no claim about its contents.

The materializer's
[`executePhase`](../proofs/jit/CloverJIT/TransferEffect.lean) copies from
the incoming state for any `V`. For each transfer from slice `A` to slice
`B`, the same calculation applies to split points and
[edge transfers](#establishing-the-successors-entry-invariant).

```text
physical_after[storage(B)] = physical_before[storage(A)]
                           = abstract_before[A]
                           = abstract_after[B]
```

The first equality uses parallel reads and
[unique destinations](#destination-uniqueness). The second uses agreement at
the source. The third is the abstract transfer. Together with the continuing
interval case, this proves transfer preservation once. Instantiate it twice.

| Domain `V` | What a definition supplies | What agreement establishes |
|---|---|---|
| Abstract values | An arbitrary value for this execution of the definition | Each read receives the intended value |
| `Option AllocationType` | `some` of the defining bundle's allocation type | Each read receives its declared type |

For the second instantiation, every available slice carries its bundle's
type in the abstract execution. Definitions establish this property. Split
transfers stay within a bundle and edge transfers connect matching types, so
both preserve it.

For each uninterrupted sequence, give every incoming live storage cell the
type of its supplying slice. Set the remaining cells to `none`.
Non-interference makes this typing well-defined. Before each phase, source
agreement establishes
[`PhaseReads`](../proofs/jit/CloverJIT/Refinement.lean). Transfer
preservation gives agreement for the next phase. Induction over the phases
yields `TraceReads`, so the initial typing witnesses `TypeConsistent` for
the whole sequence.

### Agreement across occurrences

Start with agreement immediately after the incoming transfers. Follow the
[timings supplied by the scan](#immutable-allocation-input).

- **Use.** Read the location in the occurrence map. Its interval covers the
  read, so non-interference protects agreement through that point. A Late
  recovery use remains protected even after an Early use of the same value
  has ended.
- **Definition.** Supply the same arbitrary value to the abstract slice and
  its assigned location. This establishes agreement for the new interval. A
  Late definition may reuse an Early input's location once that input's
  coverage ends. For a temporary or clobber, no use observes the defined
  value. Non-interference protects every other value needed during its
  interval.

Every value needed at the next transfer boundary either retained agreement
or acquired it at a definition. For a path ending in a side exit, apply the
use case to each recovery occurrence. The argument requires no
interpretation of the operation or its branch condition.

### Establishing the successor's entry invariant

For each supplied `BlockEdge edge argument parameter`, prove that executing
the selected edge's parallel set establishes

```text
after[location(parameter)] = before[location(argument)]
```

Here `before` is the state after the common block-exit transfers.

The occurrence map supplies both locations whether packing skipped the
merge, the endpoints still share a slice, or a later split separated them.

Every argument is an Early use at exit, so agreement holds at its assigned
location. All transfers read that same state, including repeated arguments.
[Destination uniqueness](#destination-uniqueness) gives the equality for
each pair, including identities omitted from the schedule.

The scanner's completeness guarantee gives a pair for every successor
parameter on the selected edge. Applying the allocator's guarantee to each
pair establishes the full entry invariant.

```text
entry(a, b):
    jump loop(a, b)

loop(i, j):
    jump loop(j, i)
```

Assign `a` and `i` to `x0`, and `b` and `j` to `x1`. The entry edge needs no
moves. The ranges of `i` and `j` overlap, so packing cannot merge them for
the backedge. Its two occurrence pairs require the parallel swap
`{ x0 ← x1, x1 ← x0 }`. Combining the two edges into one set would lose
which values the selected edge supplies.

The scanner must expose every value live into a block through its
parameters. Agreement for those parameters therefore suffices to start the
block. Given the function entry invariant, induction over executed edges
covers backedges as well as forward edges.

## Materializer contract

To apply the block theorem, attach each parallel set to the correct boundary
and validate the complete sequence there. This is where numerical positions
acquire their interpretation in the original graph.

### Transfer placement

For every active split point `P`, the
[exclusive end index of its source](#bounding-a-split-point-by-its-definition-and-use)
identifies a use `U` with supplying definition `D` such that
`Next(D) ≤ P ≤ Early(U)`. Packing preserves this definition–use group.
The scanner places the group in one block and
[numbers its boundaries consecutively](#position-numbering). Every even
position in those bounds therefore denotes a real transfer boundary,
including positions with no occurrence of the value being split.

Publication maps `P` back to the instruction it precedes or the block
whose exit it denotes. Edge transfers use the explicit `BlockEdge`
connections.

A block parameter is a Late definition. The earliest legal split after it is
`Next`, the Early boundary of the block's first instruction. By then, each
parameter already holds its value in its assigned location, either through
the [fixed ABI requirement](#instruction-fidelity) at function entry or
through a transfer on the selected incoming edge.

**No separate entry transfer point is needed.** Publication leaves
`AllocatedBlock.entry` empty and attaches the first split transfers to the
instruction they precede. If the body is empty, the terminator is that first
instruction.

| Transfer boundary | Materializer attachment |
|---|---|
| Early of a body instruction | `instruction.before` |
| Early of the terminator | `beforeTerminator` |
| Block exit after a branch | `exit` |
| Individual successor edge | `edge.moves` |

Publication must place exactly the transfers derived for each boundary at
its [attachment](../proofs/jit/CloverJIT/Block.lean). The materializer's
[`schedule_coverage` theorem](../proofs/jit/CloverJIT/BlockProofs.lean) then
gives their execution order, including exit before the selected edge.

### Splitting after the terminator

The [scanner](../src/jit/live_range_scanner.cpp) places edge argument uses
at block exit, after the terminator. A split there reads the source slice's
location **after the branch has selected an arm**. The split destinations
supply the edge arguments. The selected edge then reads those exit locations
and supplies the successor parameters.

Suppose the branch tests `x1` and a live value arrives at exit in `x0`. The
split assigns its exit slice to `x1`. The two successors expect the
corresponding parameter in different registers.

```text
Branch         test x1
Block exit     { x1 ← x0 }
True edge      { x2 ← x1 }
False edge     { x3 ← x1 }
```

Moving the exit copy before the test of `x1` could change the chosen arm.
Combining the exit and edge writes in one parallel set would pass the old
condition to the successor. These are distinct transfer points. The
[materializer](jit-register-allocation-materialization.md#exit-and-edge-order)
composes the full exit set with each arm's own set in that order. The true
arm gets the incoming `x0` in `x1` and `x2`. The false arm gets it in `x1`
and `x3`.

**Publication keeps block exit separate from the individual edges.** The
current materializer can fold the exit transfers into each edge. A future
materializer could instead emit the common transfers once between the
comparison and the conditional branch. In this example, once the comparison
has read `x1`, the copy `x1 ← x0` can run before the branch if the backend
guarantees that the entire copy sequence preserves the condition flags and
any other state the branch reads. This can avoid duplicating copies and
creating extra edge blocks. The allocator exposes both options without
choosing a lowering.

### Storage compatibility

The materializer's
[`CompatibleStorage`](../proofs/jit/CloverJIT/Transfer.lean) requires
interfering program storage identities mentioned in a sequence to be equal.
Prove the implication once for all valid program locations.

- Two interfering register accesses name the same physical register because
  register storage identity ignores access width.
- Registers and stack cells never interfere.
- Two interfering stack accesses cover the same whole cell by the
  [frame layout contract](#projecting-stack-locations). Their byte extents
  are identical, including when either access is fixed.

Restricting this result to the locations mentioned by any uninterrupted
sequence establishes `CompatibleStorage`.

### Schedule validity

To apply [`materialize_sound`](../proofs/jit/CloverJIT/BlockProofs.lean),
the target proves reflexive interference and
[`ScratchSafe`](../proofs/jit/CloverJIT/Transfer.lean). Its scratch
disjointness obligations quantify over every `ProgramStorage` value.
The [target's representation](#register-eligibility) makes this exclusion
hold even for live-through values absent from the transfer schedule.
The materializer needs neither an enumeration of program locations nor a
change to its theorem.

Publication must establish `ValidSchedule` for each block. By
`validSchedule_iff`, check the complete sequence at each position. The empty
entry sequence leaves only the first instruction's transfers at entry. At
exit, check the common transfers followed by each arm separately.

[`ValidSequence`](../proofs/jit/CloverJIT/InferenceProofs.lean) has two
parts.

- **Type consistency.** Instantiate
  [transfer preservation](#transfer-preservation-over-an-arbitrary-value-domain)
  with `Option AllocationType` to establish the required source types.
- **Storage compatibility.** The
  [frame layout and register identities](#storage-compatibility) establish
  this for all program storage, hence for every sequence.

A phase may reload a SIMD64 value and store a GPR64 value into the same
eight-byte cell. A subsequent read of that cell must then use GPR64 until
another write changes its type. The
[current verifier](../src/jit/allocation_verifier.cpp) checks reads and
writes in this order.

#### Type consistency across block exit and edge transfers

Block exit and the selected edge are distinct transfer points in one
uninterrupted sequence. Let `exit` and `edge` be their transfer traces and
`σ` the typing supplied by agreement before exit. Apply
[`TraceReads.append_iff`](../proofs/jit/CloverJIT/Refinement.lean).

```text
TraceReads σ (exit ++ edge) ↔
  TraceReads σ exit ∧ TraceReads (execute σ exit) edge
```

Prove the first conjunct once for the common exit. Transfer preservation
establishes agreement under `execute σ exit` for every edge argument. Each
arm reads its arguments from that state, and each argument has the same
allocation type as its corresponding successor parameter. This gives the
second conjunct separately for each arm. The existing agreement invariant
suffices without any additional allocation constraints.

## Composing allocation and materialization

**Claim.** Correct packing and a complete valid assignment preserve scanned
value flow through materialization. Assume a well-formed scan, faithful
boundary placement, complete edge connections, a valid frame layout and the
materializer's target assumptions. Compare the same path and the same
sequence of definition values before and after allocation, starting with
agreement at function entry.

1. Packing preserves each definition and its uses. On the
   [final partition](#abstract-value-flow-on-the-final-partition), every
   split transfer preserves the supplying definition, so abstract slice
   storage delivers its value to every use.
2. [Frame layout](#spill-slot-frame-layout) preserves non-interference. The
   occurrence map therefore identifies protected storage for every read.
   [Transfer preservation](#transfer-preservation-over-an-arbitrary-value-domain)
   establishes agreement after the parallel transfers and supplies the
   incoming typing for each [valid schedule](#schedule-validity).
3. Apply [`materialize_sound`](../proofs/jit/CloverJIT/BlockProofs.lean) to
   each block. `Block.Refines` preserves the original instructions and
   routing. At each scheduled position,
   [`Refines.values` and `Refines.types`](../proofs/jit/CloverJIT/Refinement.lean)
   give equal final values and types at every program storage location and
   legal reads throughout the copy sequence. Apply this once to the complete
   sequence at that position. For a selected arm this includes both exit and
   edge transfers, even if lowering eliminates an intermediate copy. Scratch
   contents need no agreement at the end.
4. Substitute sequential copies for each complete transfer sequence.
   [Occurrences](#agreement-across-occurrences) carry agreement to the next
   boundary. Each
   [selected edge](#establishing-the-successors-entry-invariant) establishes
   agreement at the successor's entry. Induction over the path covers
   backedges and repeated executions of a definition.

On well-formed, feasible inputs,
[successful allocation](#successful-allocation) supplies the complete
assignment. Relating these paths and definition values to MachineSSA and
emitted code is the separate [instruction fidelity](#instruction-fidelity)
obligation.

### Future optimization

Eliminating redundant stores is an independent optimization. It would
require changing the value-flow proof. If a store is omitted, the receiving
slice can no longer rely on a transfer to establish agreement. Prove that
the slot already holds the required value and allocation type on every path
reaching that point. Reusing the same slot after a gap gives no such
guarantee.

## Verification plan

These are proof sketches. The proposed theorems still need Lean proofs and
inclusion in the [axiom audit](../proofs/jit/CloverJIT/Audit.lean).

### Proof obligations

| Layer | Result to check |
|---|---|
| Scanner and backend | Separately prove [instruction fidelity](#instruction-fidelity), well-formedness and backend feasibility for each supported target and ABI. |
| Packing | Prove [`PackingCorrect`](#packing-correctness) once for the immutable bundles, preserving every scanned definition–use group and allocation type. |
| Assignment | Establish [`Valid`](#state-invariants) initially and preserve it through `Place` and `Split`. Check the [cached requirement summary](#slice-location-requirements) and [eviction rank](#eviction-ranks) against the slice. |
| Strategy | Prove termination for every permitted choice and progress for feasible inputs. |
| Value flow | Prove agreement on the supplying definition for every split transfer. Project the final partition to physical storage and show that every supplied edge connection is satisfied. |
| Frame layout | Preserve and reflect interference. Prove whole-cell storage compatibility for fixed and spill locations. |
| Materializer interface | Establish destination uniqueness and validate each complete transfer sequence. Discharge scratch and interference assumptions for the target. |
| Composition | Apply block refinement after attaching transfers to the correct boundaries. Use scanner completeness to lift the per-connection result to all successor parameters. |

### Local proof checks

For the isolated flexible-register model, check the three capacity bounds
and the [placement lemma](#case-3--flexible-register-requirements) for each
nonempty phase set. With fixed demands accounted for
and only unsplittable flexible register requirements pending, the
[global measure](#global-termination-measure) reduces to the lexicographic
pair `(pendingFull, pendingHalf)`. Check that placing a full interval
decreases this pair even when it displaces two halves.

### C++ correspondence

Independent strategies can legitimately choose different registers. Replay
the same packing and assignment decisions in Lean and C++. Compare slice
coverage, occurrence assignments and transfer effects.

- Include rejected steps, repeated splits and multiple evictions.
- For repeated arguments, vary the order of binary cuts while holding the
  final assignment fixed. The parallel transfers should agree.
- Check swapped loop parameters and both arms of a post-terminator split
  that overwrites the condition register.
- Check multiple reloads from one source at a split point and reuse of a
  spill slot by another value between two spills of the first value.

The existing
[materializer differential tests](jit-register-allocation-materialization.md#differential-tests-for-the-materializer)
begin downstream of this comparison. Neither differential suite would
constitute a proof of C++ equivalence. The scan from MachineSSA and the
target's instruction contracts also remain separate from the allocator
theorem.
