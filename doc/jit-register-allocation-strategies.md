# JIT Register Allocation Strategies and Proofs

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Proof sketches only. The proposal builds on the C++ allocator and the Lean materializer. |
| Scope | Bundle packing, assignment strategies, termination, successful allocation and transfer derivation |
| Owning layers | Target preparation supplies feasible constraints. Liveness supplies ranges and connections. Allocation assigns bundle slices and publishes occurrence locations and transfers. Materialization lowers transfers. |
| Source baseline | C++ and Lean sources at `cd82278560c03097991dd05a06e6a2b8417a4da6` |

The generic allocator has two proposed guarantees for every permitted strategy.

1. **Termination.** Every well-formed input finishes, even when its
   constraints are infeasible. The result may be an allocation failure.
2. **Successful allocation.** Every well-formed input satisfying the
   [backend feasibility contract](#backend-feasibility-contract) finishes
   with a complete assignment satisfying all constraints.

Well-formedness requires valid ranges, operand references, timings,
registers and allocation types. Two independent simultaneous register inputs on a
one-register target can meet those structural rules and still be infeasible.
Changing the cost model should require no new proof of either guarantee.

The scanner builds **live ranges**. Packing combines ranges with
the same allocation type and disjoint coverage into **bundles**.
Each bundle owns an immutable occurrence list and an ordered list of
**slices**, initially just one. Each slice selects consecutive occurrences
by index and can receive or supply a value at its endpoints.

The strategy selects an unassigned slice and chooses a permitted step.
`Place` assigns a location, evicting lower-ranked conflicts if necessary.
`Split` replaces the slice with two unassigned slices. If neither operation
is legal, allocation fails.

```text
MachineSSA + target constraints
        │  prepare operand timing and scan live ranges
        ▼
ranges, occurrences, reservations and connections
        │  pack ranges, then create one slice per bundle
        ▼
valid partial assignment ◄──────┐
        │                       │
        ├── Place or Split ─────┘
        ├── blocked slice ─────────────────────► failure
        │
        ▼
complete assignment
        ├── occurrence locations ──────────────► emission
        └── parallel transfers ──► materializer ─► emission
```

The proof has three parts. [Preservation](#preservation) keeps the
assignment valid. [Termination](#termination-independent-of-cost) rules
out infinite runs. [Progress](#progress-for-any-unassigned-slice) rules
out blocked slices on feasible inputs.

**Allocation correctness is relative to the scanned allocation problem.**
Instructions remain opaque. For a complete valid assignment, the
[publication theorem](#publishing-the-result) must show that occurrence
locations and parallel transfers preserve the value flow specified by
the scan, including recovery uses and edge arguments.

The scanner must separately connect that specification to MachineSSA.
The backend has two independent obligations. [Feasibility](#backend-feasibility-contract)
ensures allocation can succeed. [Fidelity](#backend-fidelity-contract)
ensures emitted instructions respect the declared effects for every
legal assignment.

The existing [Lean block theorem](../proofs/jit/CloverJIT/BlockProofs.lean)
proves that lowering preserves the effect of a [valid schedule](#schedule-validity)
given safe scratch registers and reflexive storage interference.

## A loop with a backedge

```text
entry(a):
    jump loop(a)

loop(i):
    j = add i, 1
    jump loop(j)
```

Suppose the add reads `i` Early, defines `j` Late and permits register reuse.
The last use of `i` ends where `j` starts. The three live ranges can fit
in one bundle. Assigning its initial slice to `x0` satisfies both edges
without a move.

| Slice assignments | Entry edge | Backedge |
|---|---|---|
| `{a, i, j} @ x0` | Identity | Identity |
| `{a, i} @ x0`, `{j} @ x1` | Identity | `x0 ← x1` |

In the second row, the allocator splits the initial slice before the
definition of `j`. The backedge still passes `j` to `i`, so it needs
`x0 ← x1`. The argument and parameter at index zero determine that
connection. Physical adjacency in the bundle says nothing about which
value crosses an edge.

## Preparing the allocation problem

**The backend chooses the instruction form and operand order before
allocation.** For a two-address add, that choice fixes which input the
result overwrites and which operand may come from memory. Swapping the
inputs would also move the `SameAsInput` constraint. Resolve both decisions
before normalization so each occurrence has an independent location
requirement. The strategy cannot commute operands during allocation.

### Immutable allocation input

The [scanner](../src/jit/live_range_scanner.cpp) and target preparation
supply the following input to [packing](../src/jit/allocation_bundles.cpp).
The proof assumes a normalized [LiveRangeScan](../src/jit/register_allocator_internal.h)
with all operand constraints resolved.

| Input | What the proof needs |
|---|---|
| Live range | Block, allocation type and nonempty half-open interval for initial packing |
| Occurrence | MachineSSA operand or result identity, structural anchor, minimum coverage and location requirement |
| Instruction constraints | Reused input index, temporaries and clobber reservations |
| Block boundaries | Legal cuts and their corresponding structural transfer points |
| CFG connections | Every edge argument paired by edge and index with a parameter of the same allocation type |
| Target resources | Available locations, physical aliasing, reserved scratch and permitted spill storage |
| Affinities | Opportunities to pack ranges together |

The target derives the register class and copy width from
[`AllocationType`](../src/jit/allocation_type.h).
For example, `GPR32` and `GPR64` both use the GPR class but copy four
and eight bytes respectively. `SIMD64` and `SIMD128` use the SIMD class
and copy eight and sixteen bytes. Different widths of the same physical
register still interfere. A type conversion requires an instruction.

The [current publisher](../src/jit/allocation_publication.cpp) derives
`GPR64` or `SIMD64` from the register class. The proposed scanner
supplies the allocation type before packing so that the allocator
can distinguish widths within a class.

An edge argument and its target parameter always remain connected,
even if packing skips their merge. The same principle applies to
[destructive inputs](#destructive-inputs).

Use the [coverage rules](../src/jit/allocation_problem.cpp) below.
`E` is Early, `L` is Late and `N` is the next instruction boundary or
block exit. Each interval includes its start and excludes its end.

| Occurrence or reservation | Minimum coverage |
|---|---|
| Early use | `[E, L)` |
| Late use | `[E, N)` |
| Early definition or full temporary | `[E, N)` |
| Late definition | `[L, N)` |
| Late clobber | `[L, N)` |

A Late use needs its value available on entry to the instruction. There is
no insertion point between Early and Late. Two touching intervals may
reuse a register there, but the allocator cannot insert a copy there.

The scanner must account for every use, including values observable at
a side exit. It orders occurrences by the start of their minimum coverage
and preserves operand order within a phase. Each program-value range
starts at its definition. The first use must have the value available
on entry to the using instruction. A temporary has its own range.
These are assumptions of the allocator proof and obligations for the
MachineSSA scanner.

### Forwarding guards

For `b = guard a`, MachineSSA keeps the name `b` so that uses relying on
the refined fact remain dependent on the guard. The guard leaves the
bits of `a` unchanged. The scanner maps `b` to the existing live range
of `a`. Later uses of either name extend that range, even when guard
motion interleaves uses of the two names.

The [current scanner](../src/jit/live_range_scanner.cpp) already shares
the range but adds a Late `ForwardingDef` occurrence. **Remove
`ForwardingDef` from the allocation occurrences.** Keep forwarding as
instruction metadata for the scanner. The normalized guard has these
requirements.

| Role | Timing | Location requirement |
|---|---|---|
| Checked input | Early | `AnyRegister` |
| Each side-exit argument | Late | `AnyLocation` |
| Forwarded result | No occurrence | Aliases the input's live range |

If the exit also captures `a`, keep its Late use separate from the Early
check. The [AArch64 constraints](../src/jit/aarch64_allocation_constraints.cpp)
give recovery its own timing even when the two operands name the same
value. The [tag check](../src/jit/aarch64_cfg_emitter.cpp) reads the
input and uses a scratch register without writing a result.

### Destructive inputs

For an instruction with one `SameAsInput` result, keep the reused input
**Early** and the result definition **Late**. Make every other input
**Late**. The backend records which input the instruction overwrites.
The assigner sees ordinary uses and definitions.

For a two-address `b = add a, c` that overwrites input zero, the three
occurrences have the following minimum coverage.

| Occurrence | Timing | Coverage |
|---|---|---|
| Reused input `a` | Early use | `[E, L)` |
| Other input `c` | Late use | `[E, N)` |
| Result `b` | Late definition | `[L, N)` |

If `a` dies at the add, its coverage ends where `b` begins.
[Try to merge their live ranges during packing](#packing-and-assignment).
While they share a slice, they share a register. If `a` remains live,
the ranges overlap and the merge fails. A later split can also separate
a merged pair. Both cases use the ordinary split rules.

The [emitter](#emitting-a-destructive-instruction) uses the assigned
locations after the boundary transfers. If the registers differ, it
copies the reused input into the result register before the instruction.
Keeping `c` live through Late prevents the result register from aliasing
`c`, so the copy cannot overwrite the other input.

### Fixed operands

A fixed use specifies where an operand is read. Record an ordinary
`FixedLocation` requirement on that occurrence. A call passing the same
value in several registers has several occurrences, one per operand.
[Splitting between occurrences](#linear-splits) lets the allocator isolate
each use. The backend need not decide whether to copy the value.

In the C++ allocator, `FixedOperandCopy` requires a Late clobber of the target
register. Retain that reservation for the call. The fixed use itself
occupies the register Early. Both phases must be accounted for.

## Backend feasibility contract

**Establish `Feasible p` once, after normalization and before packing.**
The predicate depends only on the [immutable input](#immutable-allocation-input).
Every assignment step can reuse the same feasibility proof.

```lean
structure Feasible (p : Problem) : Prop where
  fixed        : FixedRequirementsCompatible p
  reservations : ReservationsCompatible p
  capacity     : SufficientRegisterCapacity p
  entry        : EntryRequirementsCompatible p
  storage      : FreshSpillStorageAvailable p
```

For each supported instruction form and calling convention, check two
properties to establish feasibility.

1. **Constraint compatibility.** The backend must never generate mutually
   incompatible constraints. Check fixed locations, physical aliases,
   reservations, clobbers and entry requirements at their declared times.
   A Late input fixed to a register clobbered Late fails this check even
   if every other register is free. Different fixed locations at successive
   uses are legal when a transfer can separate them.
2. **Occurrence capacity.** Count register requirements **at the same
   instruction position**. For each register class, check Early and Late
   separately at each instruction. A full interval counts at both positions
   and must keep one register throughout. After accounting for fixed demands
   and reservations, apply the [three capacity bounds](#local-feasibility-in-three-bounds).
   With two available registers, three independent Early inputs exceed
   capacity. Two Early-only inputs and one Late result fit when the result
   can reuse either input register.

The allocation model also assumes fresh abstract storage is available
for spillable values.

**Backend feasibility is independent of instruction scheduling.** For a
given instruction form, target and ABI, the timing and number of operands,
results and temporaries determine the minimum register demand. Scheduling
can change live ranges, pressure and spill costs.

Count independent occurrences separately even when they name the same
SSA value. Count the reused input and result at their respective phases.
The proposed backend theorem lifts the local results for each supported
calling convention to every supported graph.

```lean
theorem aarch64_feasible (g : MachineSSA) (h : SupportedAArch64 g) :
    Feasible (prepareAArch64 g)
```

### Local feasibility in three bounds

The counting argument applies to one instruction and one class
of interchangeable, non-aliasing registers. Check fixed demands for
conflicts first. Reserve their locations in the relevant phases, including
fixed demands still awaiting placement. Include clobbers as reservations.
Let `A` and `B` be the sets left available Early and Late respectively.

After normalization, count each remaining register-required operand
occurrence separately, including repeated inputs and requirements
already assigned. Include register temporaries. Let `e` count Early-only
intervals, `l` Late-only intervals and `f` full intervals. Each flexible
requirement accepts any register in the class available for its duration.
The [two-address add](#destructive-inputs) with three flexible register
occurrences contributes `e = l = f = 1`. It fits two registers because
the reused input and result can share one.

```text
f + e ≤ |A|
f + l ≤ |B|
f     ≤ |A ∩ B|
```

These bounds are necessary for the independent demands in the backend
contract. Simultaneous demands must fit in distinct registers and a full
interval keeps one register throughout.
For sufficiency, pick any `f` distinct registers in the intersection.
Remove them from both sets. The first two bounds leave enough registers
to assign each half independently. If operands have different subsets
of eligible registers, this counting argument alone does not apply.

### Repeated inputs and register pressure

Consider an `mla` form with three Early register inputs and one independent
Late result. Both `mla(a, b, c)` and `mla(a, a, c)` contribute `e = 3`
and `l = 1`. The two occurrences of `a` may initially share a register.
Splitting between them can raise actual Early pressure from two registers
to three. The backend already allowed for all three.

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
`B = {x2}` have empty intersection. There is no transfer point inside
the call. Adding a register free in both phases makes the case feasible.
If the value can instead stay on the stack throughout, it contributes
nothing to `f`.

### Register demand and live-through values

The [allocator tests](../tests/test_jit_register_allocator.cpp) distinguish
two cases that currently produce the same error.

- `RejectsRegisterPressureWithoutSplitting` supplies one register for two
  distinct simultaneous register inputs. This violates local feasibility.
- `RejectsSpillCarrierWithObservableCallOperand` needs the argument in a
  register Early and after the call. The call defines `x0` and clobbers
  `x1`. Preserving a stack copy while supplying a register operand would
  require support beyond the current carrier policy.

In the proposed model, keep the Early use in a register and split off
the continuation at the same boundary. It can occupy a fresh spill
location across the call. Only a mandatory full-instruction register
requirement contributes to `f`. Publication must still deliver the
preserved value to every later use, including recovery.

## Backend fidelity contract

For every legal assignment, the backend must show that the emitted
instruction sequence implements the declared effects. This includes
any [move for a destructive input](#emitting-a-destructive-instruction).

- Read the assigned inputs according to their Early and Late timings.
- On normal continuation, produce the specified results in the assigned
  locations. On a side exit, keep each recovery input readable until
  its declared use.
- Restrict writes to allocator-visible storage to the declared results,
  temporaries and clobbers at their permitted times.

For example, omitting a scratch register from the clobber set can leave
the capacity bounds satisfied while allowing the instruction to destroy
a live value. The allocator assumes fidelity when relating its abstract
execution to target code. Its progress proof uses feasibility alone
on well-formed inputs.

## A valid partial assignment

Packing fixes the order of each bundle's occurrences. Definitions
include results, block parameters and temporaries. Uses include
instruction inputs, recovery uses and edge arguments. Each occurrence
retains its MachineSSA identity for publication.

```lean
structure Slice where
  beginIdx : Nat
  endIdx   : Nat
  incoming : Option SplitPoint
  outgoing : Option SplitPoint
  location : Option Location

structure Bundle where
  allocationType : AllocationType
  occurrences    : List OccurrenceId
  slices         : List Slice

structure State where
  bundles : List Bundle
```

### Slice indices and split points

A **bundle slice** selects the half-open index range `[beginIdx, endIdx)`
in its bundle's immutable list. An occurrence index identifies an operand
or definition. A program position describes its timing. Three arguments
of `call(a, a, a)` have distinct indices even though they share a position.

A **transfer boundary** is a position in a block where a parallel
transfer can execute. A **split point** pairs a bundle with such a
boundary. It becomes active when a cut connects slices there.

- `incoming = P` identifies a **destination slice** that receives the value at `P`.
- `outgoing = P` identifies the **source slice** that supplies the value at `P`.

### Slice grammar

Read the incoming field, the selected occurrences and the outgoing field
in that order. The following grammar describes the complete structural
invariant of one slice.

```text
Slice = Incoming Outgoing
      | (Incoming Use+ | Def Use*) (Def Use*)* Outgoing?
```

`Incoming` and `Outgoing` denote present endpoints. Only `Def` and `Use`
occupy occurrence indices. The first alternative is an [empty slice](#empty-slices)
carrying a value between two split points. The second requires at least
one occurrence. Each group starts with the origin of one interval, and
only the final group can supply an outgoing transfer.

The grammar describes slice structure. The [state invariants](#state-invariants)
also constrain timing and how endpoints connect across slices.

### Physical coverage

Scan the selected occurrences in order, applying the
[minimum coverage rules](#immutable-allocation-input).

1. If the slice has an incoming point, start an interval there.
   Otherwise its first occurrence must be a definition.
2. Each definition starts a new interval with its minimum coverage.
   Keep the previous interval at its existing extent. For each use,
   extend the current interval as needed to cover the use.
3. If the slice has an outgoing point, extend the final interval at
   least to that point. Take the union of the intervals, keeping gaps.

An empty index range with incoming `P` and outgoing `Q` covers `[P, Q)`.
A single Early use received at `E` covers `[E, L)`. A source slice
retaining that use still covers it even when its outgoing point is `E`.

### State invariants

`Valid p s` describes a partial assignment, including unassigned slices.

1. Each bundle's slices partition its occurrence list in order. The
   first index is zero, adjacent indices meet and the final index is
   the list length. Each slice satisfies `beginIdx ≤ endIdx`.
2. Each slice satisfies the [slice grammar](#slice-grammar). Each endpoint
   respects the timing of the value it carries. An empty slice's incoming
   point strictly precedes its outgoing point in the same block.
3. **Every physical interval in a slice has exactly one origin**, either
   a definition or an incoming transfer, followed by zero or more uses.
   The origin precedes all its uses in execution order within one block.
   Only the first interval can start with an incoming transfer. Only the
   final interval can supply an outgoing transfer, which must also follow
   its origin. A temporary has no uses. Intervals in one slice have
   the bundle's allocation type and are pairwise disjoint.
4. Each assigned slice satisfies its location requirements and reservations.
5. Assigned slices whose coverage overlaps cannot occupy aliasing
   locations. Include temporaries, clobbers and spill storage.
6. Each slice belongs to one bundle. Slices of the same bundle can
   overlap physically, so sharing a spill location requires a conflict check.
7. Each active split point has exactly one [source slice](#finding-the-source-slice)
   with that outgoing point and one or more later slices with that
   incoming point. At most one interval in the bundle strictly crosses
   any legal transfer point. At an active point, any such interval must
   be the final interval of the source slice.

Two uses in one unassigned slice can require different fixed registers.
The slice is valid but cannot be placed as a unit. The current
[constraint splitter](../src/jit/location_constraint_splitter.cpp) handles
this before assignment. The proposed loop handles it with the same
`Split` operation used to relieve register pressure.

## Packing and assignment

**Pack before splitting.** Start with one bundle per live range. Process
a finite sequence of merge requests, skipping redundant requests and
accepting a merge only when the allocation types are identical and
physical coverage is disjoint. Loop depth and expected copy cost can
guide the order.

Try to merge each edge argument with its target parameter and each
reused input with its result. **Merging expresses the preference for
one register.** The assigner can separate the two only by splitting
their slice.

After the last merge, freeze each bundle's `n` occurrences in program
order. Give it one unassigned slice with indices `[0, n)` and no endpoints.
Discard the scanner's live range IDs.

### Bundle identity after packing

Both children stay in the same bundle. They inherit its allocation
type and index its immutable occurrence list. The bundle also scopes
each split point, so [transfer reconstruction](#reconstructing-split-transfers-in-one-pass)
can connect one source to all its destinations. [Physical spill-slot
allocation](#physical-spill-slots) works independently across bundles.

### Two assignment primitives

The [C++ assigner](../src/jit/register_assigner.cpp) probes locations,
identifies conflicts and requeues work. The proposed model permits two
operations on an unassigned slice.

| Step | Required evidence | Effect |
|---|---|---|
| `Place(sl, location)` | The location satisfies all requirements of `sl`, respects reservations and every conflicting occupant ranks strictly below `sl` | Unassign exactly those occupants and assign `sl` to the location in one step |
| `Split(sl, cut)` | The index and any required transfer point satisfy the [cut rules](#linear-splits) | Replace `sl` with an unassigned prefix and suffix in the same bundle |

Two slices conflict if their physical coverage overlaps and their
locations alias. `Place` evicts all conflicting slices and assigns the
selected slice atomically. A separate eviction step could repeatedly
undo and restore the same assignment.

### Eviction ranks

Structural rank determines which evictions are legal. Spill weights
guide the choice among legal steps and can change after every decision.
The ranks, from highest to lowest, are as follows.

1. Unsplittable slices requiring a fixed location.
2. Unsplittable flexible register requirements covering both phases.
3. Unsplittable flexible register requirements covering one phase.
4. Slices that can split or use arbitrary spill storage.

A splittable slice stays in the lowest rank even if one occurrence
requires a fixed register. A register preference or a change in spill
cost never changes a rank.

Consider one instruction with two registers and three distinct requirements.

| Requirement | Coverage | Partial assignment | Feasible assignment |
|---|---|---|---|
| Input | `[E, L)` | `x0` | `x0` |
| Result | `[L, N)` | `x1` | `x0` |
| Temporary | `[E, N)` | Unassigned | `x1` |

Assume all three require a register, the result may reuse the input, and
these intervals are already minimal. The partial assignment is valid.
The temporary has no free register. Equal ranks would prevent eviction,
and no interval can be split.

To reach the last column, place the temporary in `x1`, evicting the
result. The result can then reuse `x0` after the input's Early use.

### Spill eligibility

**A fresh abstract spill location is always available.** A slice can
use it if every occurrence in the slice permits arbitrary spill
storage. The split points impose no register requirements. In
particular, a slice with an empty index range can always use a fresh
spill location.

| Requirement | Permits a fresh spill location |
|---|---|
| `AnyLocation` | Yes |
| `AnyRegister` | No |
| `FixedLocation(loc)` | No. Placement must use `loc` itself. |

A fixed frame slot does not permit arbitrary spill storage just because
both are in memory. Preparation must express any recovery restrictions
in the occurrence requirements. Use `Place(sl, S)` with a fresh abstract
location `S` for that slice. Physical slot reuse is decided later.

### Linear splits

Choose an index `k` in a slice `[i, j)`, allowing `i ≤ k ≤ j`. Replace
that slice in its bundle with two unassigned slices `[i, k)` and `[k, j)`,
in that order. All other slices keep their indices and assignments.

**Between independent values.** If `i < k < j` and occurrence `k` is
a definition, cut without a transfer. The left slice keeps the parent's
incoming point and the right keeps its outgoing point. The two new
inner endpoints are absent. This includes separating a reused input
from its result. The [emitter](#emitting-a-destructive-instruction)
still handles any necessary move.

**Within one value.** Choose a transfer boundary in the same block.
Let `R` be the bundle's split point at that boundary.
Read one lower bound and one upper bound from the cut's neighbors.
At an outer index, use the corresponding endpoint. If that endpoint
is absent, the cut there is illegal.

| Side | Neighbor | Required bound |
|---|---|---|
| Left | Definition `D` at index `k − 1` | `Next(D) ≤ R` |
| Left | Use `U` at index `k − 1` | `Early(U) ≤ R` |
| Left | `k = i`, incoming `P` | `P < R` |
| Right | Use `U` at index `k` | `R ≤ Early(U)` |
| Right | `k = j`, outgoing `Q` | `R < Q` |

`Early(U)` is instruction entry even for a Late use, or
[block exit](#splitting-after-the-terminator) for an edge argument.
`Next(D)` is the first boundary after the defining instruction. For a
block parameter, `Next(D)` is the [Early boundary of the first instruction](#transfer-placement),
which may be the terminator. No transfer executes between Early and Late.

### Updating split points

For a transfer cut, the left child keeps the parent's incoming point
and the right child receives `R`. The other two fields follow from
whether the parent already refers to `R`. A dash means absent.

| Parent at `R` | Left outgoing | Right outgoing |
|---|---|---|
| Neither endpoint | `R` | Parent's outgoing |
| Incoming at `R` | Absent | Parent's outgoing |
| Outgoing at `R` | `R` | Absent |

When the parent receives at `R`, both children receive from the
existing source. When the parent supplies `R`, the left child becomes
the source and the right child becomes another destination.
The two cases cannot coincide because a source precedes every
destination in its bundle.

### Repeated call arguments

Pack `a`'s definition and the three arguments of `call(a, a, a)` at
indices 0 through 3. Cut at indices 1, 2 and 3, all at point `P`.
The first cut establishes A as the source. Each subsequent cut shares
the incoming reference. No occurrence moves or changes index.

| Slice | Indices | Occurrence | Incoming | Outgoing |
|---|---|---|---|---|
| A | `[0, 1)` | Define `a` | — | `P` |
| B | `[1, 2)` | Operand 0 | `P` | — |
| C | `[2, 3)` | Operand 1 | `P` | — |
| D | `[3, 4)` | Operand 2 | `P` | — |

### Empty slices

Two cuts at the same index but different points `P < Q` isolate a
slice with no occurrences. It carries the value between those points.
It may use a register or spill storage. A further cut at the same index
requires `P < R < Q`.

```text
                    Indices   Incoming   Outgoing
Before              [k, k)       P          Q

After, left         [k, k)       P          R
After, right        [k, k)       R          Q
```

The children can use different registers. If the points are consecutive
in transfer order, no further cut exists.

### Values that survive an instruction

An Early use retained by the left slice needs its register throughout
`[E, L)`, even when the right slice receives the same value at `E`.

For example, suppose `b = add a, c` reads `a` in `x0` Early and writes
`b` in `x0` Late. The next instruction, `d = mul a, b`, still needs `a`.
Split `a` before the add and retain the add's use on the left.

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
Ordinary interference rules exclude assigning both children to `x0`
during Early. A further split before the multiply would let the
continuation use a spill slot until the reload. When no use is retained,
the children can touch without overlapping and an identity transfer
can disappear.

## Strategy interface

```lean
structure Strategy (p : Problem) where
  select : (s : State) → Reachable p s → Unfinished s → {sl // Unassigned s sl}
  choose : (s : State) → Reachable p s → (sl : SliceId) →
    Unassigned s sl → Nonempty (PermittedStep p s sl) → PermittedStep p s sl
```

The strategy selects any unassigned slice. If a legal step exists, the
strategy must return one in finite time. The allocator checks legality.
It may report failure only after ruling out every placement and split
for the selected slice. The [progress theorem](#progress-for-any-unassigned-slice)
excludes that outcome on feasible input.

### Choosing a split point

**The strategy can search the same legality relation in either direction.**

- **Constraint-driven splits start inside the slice.** Two consecutive
  uses require different fixed registers. Even with every other slice
  unassigned, no single location satisfies both. Start with the occurrence
  cut between them and ask which transfer points are legal.
- **Pressure-driven splits respond to other slices.** The slice may fit
  a register in isolation, but another slice occupies it over part of
  its coverage. Start with a transfer point near the overlap and ask which
  occurrence cuts are legal there.

One split can resolve both conflicts. Suppose a slice needs `x0` at
its first use and `x1` at its last. Between those uses another slice
starts occupying `x0`. If `x1` is free for the suffix, cutting just
before the overlap satisfies both fixed uses without evicting the
other slice. Deferring the cut lets the strategy use the assignments
already made when choosing among legal boundaries.

A legal cut can leave the immediate conflict unresolved. Compare cuts
using loop depth and block and edge weights. A loop header can have a
cold entry edge and a hot backedge. Charge each transfer where it runs.

For a value carried unchanged around a loop, favor a spill slot `S`
for the loop parameter and backedge argument. With the outer ranges
in separate slices, the entry and exit edges can use different registers.

```text
                 before loop       loop        after loop
Location             x0              S             x1
Edge transfer                     S ← x0          x1 ← S
```

Reloading into `x1` costs the same as reloading into `x0` here. Keeping
the two outer portions in one slice would force the same register on both
sides and could cause an eviction after the loop. If an edge bypasses
the loop, its affinity can still favor matching registers.

The choice of cut affects cost. Every legal cut consumes one unit of
the same [split budget](#bounding-splits-per-bundle).

## Preservation

Packing must establish the [state invariants](#state-invariants) for
the initial assignment. Each permitted step must then preserve them,
even on infeasible input.

```lean
theorem preservation (valid : Valid p s) (step : PermittedStep p s sl)
    (next : applyStep s step = t) : Valid p t
```

The scanner supplies disjoint occurrence sets, one per live range.
Each range starts with a definition followed by zero or more uses.
Packing concatenates these groups in program order because the ranges
being merged do not overlap. Each definition remains the sole origin
of its interval.
Each accepted merge preserves the common allocation type and disjoint
physical coverage. Every slice inherits its bundle's allocation type,
including an empty slice carrying a value between split points.
Initially no slice has an assignment or split transfer.

`Place` leaves the indices and endpoints unchanged. The new assignment
respects all requirements and reservations. Every conflicting slice
loses its assignment in the same step. For `Split`, prove the following
properties together by induction over legal cuts.

### The distinct-occurrence invariant

Replacing `[i, j)` by `[i, k)` and `[k, j)` preserves the partition even
when one or both ranges are empty. Every occurrence index still belongs
to exactly one slice. No split can reorder occurrences or add register
requirements. This is the injection used in the placement proof.

### Endpoint compatibility

A cut before an independent definition leaves every interval with its
original origin. Both children are nonempty and the right child starts
with that definition.

A transfer cut divides one interval. The left part keeps its origin.
The incoming transfer at `R` is the sole origin of the right part,
even when the cut reuses an existing point. All later definitions
still start their own intervals. The endpoint bounds also cover the
cases with no occurrences on one side.

- At `k = i`, the left child is empty. The strict lower bound requires
  an incoming `P < R`, so its endpoints are `P` and `R`.
- At `k = j`, the right child is empty. The strict upper bound requires
  an outgoing `Q > R`, so its endpoints are `R` and `Q`.

For an empty parent both checks apply. Both children remain valid.
The [repeated-point rules](#updating-split-points) cannot remove a
required endpoint from an empty child because the corresponding
inequality is strict.

### Physical coverage after a split

For a transfer cut in an interval `[a, b)`, the [lower bound](#linear-splits)
comes from a definition, a use or the incoming point at `a`. Each gives
`a ≤ R`. The right neighbor is either a use whose minimum interval
extends beyond `R`, or an outgoing point `Q` with `R < Q ≤ b`.
Thus `a ≤ R < b`.

The left interval keeps its start and the right starts at `R`. Neither
can extend past `b` because every selected occurrence and endpoint was
already covered or lies at the cut. The children may overlap. Each
child's physical coverage is a subset of its parent's. Independent
intervals pass unchanged to one child, preserving internal non-overlap.

### Finding the source slice

Fix a bundle. An interval `[a, b)` **strictly crosses** a legal transfer
point `Q` when `a < Q < b`. Prove two properties together by induction.

1. If `Q` is active, exactly one slice has `outgoing = Q` and at least one
   has `incoming = Q`. The source precedes all destinations in slice order.
2. At most one interval strictly crosses `Q`. **If an interval strictly
   crosses an active transfer point, it must be the final interval of
   the source slice.** The outgoing point supplies the slice's final
   value. Earlier intervals are disjoint and end before that value
   can be supplied.

Initially no point is active and packing gives disjoint intervals.
Placement changes neither property. A cut separating independent
definitions keeps the final interval and outgoing point together on
the right. Every cut replaces one slice with two adjacent slices,
preserving their order relative to all other slices.

#### At the chosen point

For a transfer cut at `P` in `[a, b)`, the [coverage bound](#physical-coverage-after-a-split)
gives `a ≤ P < b`. Apply the [endpoint rules](#updating-split-points).

- If `a = P`, the interval must start at an incoming point. A definition
  could supply a transfer only after its instruction. Both children
  receive from the existing source and neither strictly crosses `P`.
- If `a < P`, the interval strictly crosses `P`. If the point is active,
  the induction hypothesis puts its outgoing reference on this very
  slice. Otherwise the cut creates the first source. In both cases the
  left child supplies `P` and the right child receives it. Only the left
  child can retain coverage across `P`, in its final interval.

#### At another point in the same block

Fix `Q ≠ P`. Each interval in a child lies inside one parent
interval. A crossing of `Q` can therefore survive only where one
already existed. If the crossing belongs to an untouched slice, it
stays there. If the parent contains the crossing, consider two cases.

- **The cut divides the crossing interval.** For `P < Q`, even a retained Late
  use ends by the next boundary, no later than `Q`. Only the right
  child can still cross `Q`, and it inherits any outgoing `Q`.
  For `P > Q`, only the left child can still cross `Q`. In this case
  `Q` must be inactive. An outgoing `Q` would bound every transfer cut
  in the final interval at or before `Q`.
- **The cut divides a different interval.** If the crossing precedes
  the cut, it passes unchanged to the left. Then `Q` must be inactive
  because the crossing interval was not final. If the crossing follows
  the cut, it passes unchanged to the right. For active `Q` it stays
  the final interval of the slice supplying `Q`.

Intervals in other blocks also pass unchanged to one child. If an active
point has no strict crossing, its outgoing reference still follows the
final interval. All existing destinations remain after their source.

This source invariant supports both the [split budget](#bounding-splits-per-bundle)
and the [publication scan](#reconstructing-split-transfers-in-one-pass).

### Value flow through a split

**Every legal split preserves value flow at every occurrence, independently
of the physical locations assigned to the slices.** To state this claim,
give each slice its own abstract storage. A definition writes a value,
a use reads without changing it, and a split point copies the source's
value to all destinations simultaneously. These copies execute at the
transfer boundary, even when a use retained by the source executes later
in the same instruction.

Compare the parent and children on the same execution, supplying the
same arbitrary values at definitions and incoming block parameters.
Show that every use reads the same value and every existing split point
supplies the same value to its destinations. The second property lets
the proof leave all other slices unchanged. Within a slice, it suffices
to follow a copied value until the next definition, which overwrites it.

#### Cut before an independent definition

```text
Before
A = incoming P [use a, use a, def b, use b] outgoing Q

After
B = incoming P [use a, use a]
C =            [def b, use b]               outgoing Q
```

B receives the same value at `P` and preserves both reads of `a`.
The first occurrence in C writes `b` before any read, so C needs no
transfer from B. The use of `b` and the destinations at `Q` receive
the same value as before. For a [destructive input](#destructive-inputs),
the Early read remains in B and the Late definition starts C. Emission
must still implement the instruction using those two locations.

#### Cut introducing a new split point

```text
Before
A = incoming P [use a, use a, use a] outgoing Q

After
B = incoming P [use a]               outgoing R
C = incoming R [use a, use a]        outgoing Q

At R    { C ← B }
```

The [cut bounds](#linear-splits) put `R` after the definition or
incoming transfer that supplied the value. Uses retained by B cannot
change it. C receives that value before its first use. Even if the cut
separates two uses in one instruction, the copy executes before both
and leaves B available for its own use.

The same argument covers empty children. An empty prefix receives at
`P < R`. An empty suffix supplies the copied value at `Q > R`.

#### Cut reusing the incoming point

```text
Before
A =            [def a]               outgoing P
B = incoming P [use a, use a, use a] outgoing Q

After
A =            [def a]               outgoing P
C = incoming P [use a]
D = incoming P [use a, use a]        outgoing Q

At P    { B ← A }  becomes  { C ← A, D ← A }
```

Both children receive the value B received. No definition in the
prefix could have changed the value needed by D. A cut after such a
definition would have to wait until at least its next instruction
boundary, strictly later than `P`. The source A stays unchanged, and
D supplies the same value at `Q`.

#### Cut reusing the outgoing point

```text
Before
A =            [def a, use a, use a] outgoing P
B = incoming P [use a]

After
C =            [def a, use a]        outgoing P
D = incoming P [use a]
B = incoming P [use a]

At P    { B ← A }  becomes  { D ← C, B ← C }
```

The suffix moved to D starts with a use at or after `P`. If it contained
a definition, its last definition would have to supply `P` after its own
instruction, which is too late. So the suffix contains only uses. C
inherits the definition or incoming point that supplied A's outgoing
value. Thus C supplies the same value to every existing destination,
including B. D receives it in the same parallel transfer and can read
it after `P`.

These four cases give an induction over legal splits, starting from the
packed bundles. `Place` and eviction leave this abstract execution
unchanged. [Publication](#publishing-the-result) must still show that
the assigned locations and derived transfers realize that execution.

## Termination independent of cost

Packing processes a finite sequence of merge requests. During assignment,
eviction can undo placements, but no step can undo a split.

### Bounding splits per bundle

Fix a bundle `b`. Let `O(b)` be its immutable occurrence count, `T` the
number of legal transfer boundaries in the program and `S(b)` its current
slice count. Classify slices by their index ranges.

1. Nonempty slices contain distinct [occurrence indices](#the-distinct-occurrence-invariant).
   There are at most `O(b)` such slices.
2. Each empty slice has an outgoing point. A point has only
   [one source slice](#finding-the-source-slice) per bundle, so there
   are at most `T` empty slices.

```text
S(b) ≤ O(b) + T
budget(b) = O(b) + T − S(b)
```

The bound uses only occurrences and transfer points. Different bundles
may each have a source at the same boundary, so count them separately.

### Global termination measure

Order states lexicographically by the following pair, smaller first.

```text
( sum of budget(b) over all bundles b,
  multiset of ranks of slices still awaiting assignment )
```

- `Split` increases `S(b)` by one, reducing that bundle's budget by one.
  All other budgets stay fixed. Child ranks can change arbitrarily.
- `Place` preserves every budget and replaces one pending rank with zero
  or more strictly smaller ranks. This decreases the well-founded multiset
  order even when a full-instruction slice evicts two half-instruction
  slices and the pending count grows.

Ranks stay fixed between splits. Thus every run ends, regardless of
worklist order or cost estimates. A run can still end in failure if
the selected slice admits no legal step.

## Progress for any unassigned slice

**Every unassigned slice in a well-formed, feasible problem is placeable
or splittable.** The proposed theorem applies to every choice of slice
in every reachable state.

```lean
theorem progress (p : Problem) (s : State) (sl : SliceId)
    (wf : WellFormed p) (feasible : Feasible p) (reachable : Reachable p s)
    (pending : Unassigned s sl) :
    Placeable p s sl ∨ Splittable p s sl
```

A slice is placeable if some location permits `Place`, including any
required evictions. It is splittable if a legal linear cut exists.
A slice may admit both operations. For example, the strategy may split
a placeable slice to avoid evicting hot occupants. To prove progress,
assume the selected slice admits no legal split. Lemmas 1–3 reduce it
to an empty slice or a single occurrence with minimum coverage.
Lemma 4 supplies a legal placement.

### Lemma 1. Separating independent definitions

Any definition after the first occurrence permits a [cut without a
transfer](#linear-splits). Thus in an unsplittable slice the only
possible definition is the first occurrence. A slice that receives
a value at its incoming point cannot contain any definition if it is
unsplittable.

### Lemma 2. Separating consecutive occurrences

After Lemma 1, a second occurrence must be a use `U`. Cut immediately
before it at `Early(U)`. If the preceding occurrence is a definition `D`,
the scanner ensures `Next(D) ≤ Early(U)`, even when the instructions
are adjacent. If it is another use, the two instruction entries are
ordered, possibly equal. Both index ranges are nonempty. Thus an
unsplittable slice contains at most one occurrence.

#### Separating uses at one instruction

Consider an addition whose overflow exit must restore the old value of
`a` to both the accumulator and interpreter register `r1`.

```text
b = AddSMIWithSideExit(a, c)
    side_exit(accumulator = a, r1 = a)
```

The [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp) writes `b`
with `adds` before branching on overflow. The add reads its inputs Early.
The result definition and [side-exit uses](../src/jit/aarch64_allocation_constraints.cpp)
are Late, so recovery must still be able to read `a` after the write.
The two interpreter slots are distinct recovery destinations. They can
read the same physical source.

| Occurrence of `a` | Timing | Requirement |
|---|---|---|
| Arithmetic input | Early | `AnyRegister` |
| Accumulator recovery | Late | `AnyLocation` |
| `r1` recovery | Late | `AnyLocation` |

There are two legal cuts in this occurrence order. **Both transfers
execute before the add**, including the cut between the two Late uses.

- **Early to Late.** Keep the arithmetic input on the left and both
  recovery uses on the right. For example, store `a` to its spill slot
  before the add. The add can then overwrite the input register with
  `b`, and the exit can recover both slots from the saved copy.
- **Late to Late.** Keep the input and accumulator recovery on the left
  and put `r1` recovery on the right. Both slices must hold `a`
  through Late. This cut buys nothing here because both recovery uses
  accept the same location. Different fixed locations would make the
  cut necessary.

The second cut illustrates why the lemma asks whether a legal cut exists
independently of whether the strategy would choose it. If both cuts are
made, the new slices read the same incoming `a` in
[one parallel set](#one-parallel-transfer-set-per-point).

### Lemma 3. Isolating minimum physical coverage

An [empty slice](#empty-slices) can use fresh spill storage. With one
occurrence, excess coverage can come only from an endpoint. Cut at the
begin index to remove a prefix or the end index to remove a suffix.

| Occurrence | Minimum | Excess before it | Excess after it |
|---|---|---|---|
| Early use | `[E, L)` | Cut at `E` | Cut at `E` |
| Late use | `[E, N)` | Cut at `E` | Cut at `N` |
| Early definition | `[E, N)` | Impossible | Cut at `N` |
| Late definition | `[L, N)` | Impossible | Cut at `N` |
| Temporary | `[E, N)` | Impossible | Impossible |

Excess on the left requires an incoming point before `E`. Excess on
the right requires an outgoing point beyond the minimum interval.
The cuts therefore satisfy the [strict endpoint bounds](#linear-splits).
For an Early use there is no transfer point at `L`, so the cut after
the use also transfers at `E`.

For example, isolate one Early use at index `i` between points `P < E`
and `Q > L`. Cut first at `i`, then at `i + 1`, both at `E`.

```text
                 Indices      Incoming   Outgoing
Before           [i, i+1)        P          Q

After, prefix    [i, i)          P          E
Early use        [i, i+1)        E          —
Suffix           [i+1, i+1)      E          Q
```

The middle slice covers exactly `[E, L)`. Both destinations receive
the value from the prefix.

A block parameter acts as a Late definition at entry. Its minimum runs
from `Entry.After` to the first instruction's Early boundary. An edge
argument acts as an Early use at [block exit](#splitting-after-the-terminator)
and covers `[Exit.Before, Exit.After)`. The successor parameter is a
separate definition connected by the edge.

### Lemma 4. Placing a minimal slice

By Lemmas 1–3, each unsplittable register requirement occupies exactly
the minimum interval of one occurrence. The
[distinct-occurrence invariant](#the-distinct-occurrence-invariant)
maps different such slices to different demands counted by
[backend feasibility](#local-feasibility-in-three-bounds). This includes
both the selected slice and each non-evictable blocker.

#### Case 1 — Spillable slices

Suppose every occurrence permits arbitrary spill storage. Choose a fresh
abstract location outside all existing assignments and reservations.
The conflict set is empty, so `Place` succeeds without eviction. This
argument also covers an empty slice.

For example, the [two Late recovery uses](#separating-uses-at-one-instruction)
of `a` may overlap after splitting. The accumulator and `r1` can each
recover from a separate spill location. A fixed stack requirement
belongs to the fixed-location case instead.

#### Case 2 — Fixed locations

**Only a minimal fixed-location slice gets the highest rank.** Its
sole candidate is the location required by its occurrence. Consider
conflicts over the slice's minimum physical coverage.

1. A conflicting reservation, such as a Late clobber of a required Late
   input register, would contradict backend feasibility.
2. Another minimal fixed slice requiring an incompatible simultaneous
   use of the same physical location would also contradict feasibility.
3. Every remaining conflicting occupant has strictly lower rank.
   `Place` can evict all of them and assign the required location in
   one step.

For example, slice A needs `x0` at instruction 1 and remains assigned
to it through instruction 3. A minimal slice B needs `x0` at
instruction 2. If A is splittable, B can evict A. When the strategy
reconsiders A, it can split off the portion that needs `x0` at
instruction 1. Giving A the highest rank would let its extended
occupancy block B even though the fixed requirements never overlap.

The same argument applies to fixed stack locations and function entry
parameters. The backend must account for physical aliases and check
simultaneous requirements at entry as well as inside instructions.

#### Case 3 — Full-instruction register requirements

Select an unassigned minimal slice requiring a flexible register
throughout one instruction. In the [local feasibility bounds](#local-feasibility-in-three-bounds),
`A ∩ B` contains the registers available in both phases after accounting
for fixed demands and reservations. Only other minimal full-instruction
register requirements can block placement there. Splittable slices and
minimal half-instruction slices have strictly lower rank.

The selected occurrence itself contributes to `f`, leaving at most
`f − 1` blockers. Each blocks one register. Since `f ≤ |A ∩ B|`, at least
one candidate remains. Even if separate Early and Late slices occupy
that register, `Place` can evict both and assign it in one step.

#### Case 4 — Early-only and Late-only register requirements

Select an unassigned minimal slice requiring a flexible register
only at Early. Among the registers in `A`, only other minimal Early-only
and full-instruction register requirements can block placement. Late-only
slices do not overlap the selected slice. Splittable slices have
strictly lower rank.

By the same distinct-occurrence invariant, each blocker accounts
for a different occurrence in `f + e` at this instruction. The selected
occurrence already contributes to `e`, so at most `f + e − 1` registers
are blocked. Since `f + e ≤ |A|`, at least one register remains where
`Place` can evict any lower-ranked conflicts and assign the slice.

For a Late-only slice, Early-only slices do not overlap. At most
`f + l − 1` registers in `B` are blocked, and `f + l ≤ |B|` guarantees
a candidate by the same argument.

### Successful allocation

The four cases exhaust the unsplittable slices. Thus every pending
slice admits a legal step on feasible input. Preservation lets us apply
this result after every decision. Termination rules out infinite runs,
so the only possible outcome is a complete valid assignment. No fairness
assumption or particular split heuristic is needed.

## Publishing the result

**The allocator publishes exactly two outputs.**

1. The **occurrence map** `location : OccurrenceId → Location` gives
   the assigned locations of instruction inputs, results, temporaries,
   side-exit arguments, edge arguments and block parameters. The emitter
   uses this map to look up each occurrence.
2. The **parallel transfer schedule** gives the materializer the
   transfers to perform at each block-local boundary and on each edge.

Once publication is complete, the allocator can discard the bundles
and slices. Neither output retains references to them.

Derive both outputs once from the final assignment and immutable input.
This replaces incremental remapping during
[splitting](../src/jit/bundle_splitter.cpp).

- **Occurrences.** Visit each assigned slice and record its location for
  every occurrence ID in its index range. The [distinct-occurrence invariant](#the-distinct-occurrence-invariant)
  ensures that each ID receives exactly one entry. For
  [destructive inputs](#destructive-inputs), the emitter compares the
  separate entries for the Early input and Late result.
- **Splits.** Copy from the source slice of each point to all slices
  with that incoming point.
- **Edges.** Derive a transfer for every argument–parameter pair on
  every edge, including repeated arguments. Keep each edge's transfers
  in a separate parallel set.

Each transfer carries its bundle's allocation type, even for stack-to-stack
copies. Split endpoints belong to the same bundle. Edge endpoints can
belong to different bundles, but the scan requires matching transfer
types. Publication can therefore obtain the type from either endpoint.

For both split points and edges, first derive the full set of transfers.
Resolve abstract spill locations in both outputs using the same
[physical slot assignment](#physical-spill-slots). Then eliminate
identity transfers and omit empty sets from the schedule.

### Physical occupancy and value availability

The publication proof must show that projecting the
[abstract slice execution](#value-flow-through-a-split) onto the
occurrence map and parallel transfer schedule preserves every read.

[Physical coverage](#physical-coverage) reserves a location. A use also
requires that the location already hold the value. **Every use must
follow the definition or incoming transfer that supplies its interval
in execution order.** A transfer at the using instruction's Early
boundary precedes both Early and Late reads. A definition in that
instruction cannot supply either read.

Consider each value-carrying interval `I = [a, b)` of slice `s` separately.
The [origin of the interval](#state-invariants) determines when its
value becomes available. Temporaries and clobbers constrain occupancy
without supplying a value to a later use.

### Transfer preservation over an arbitrary value domain

Let `V` be any type. Give each slice abstract storage and each physical
storage identity a value in the same domain. Write `storage(s)` for
the storage identity of the location assigned to slice `s`.

```text
abstract : SliceId → V
physical : Storage → V

agrees(s) := physical[storage(s)] = abstract[s]
```

At a block-local transfer boundary `P`, require agreement on each side
of the parallel transfers according to when the value is available.

```text
Immediately before the parallel transfers
    a < P ≤ b                              → agrees(s)

Immediately after the parallel transfers
    a ≤ P < b  and  (a < P or I starts with an incoming transfer)
                                           → agrees(s)
```

The before condition includes a source ending exactly at `P`. The
after condition covers two cases.

- **Continuing interval** (`a < P < b`). Agreement already held before
  the transfer. Every destination occupies its location at `P`, so
  non-interference protects the continuing value from all writes.
- **Receiving interval** (`a = P`). The source reaches `P` from the
  left. The parallel transfer reads its pre-transfer value and writes
  it to the destination in both executions. If the source ends at `P`
  and the locations coincide, agreement holds without a move.

An Early definition starting at `P` already reserves its location, but
the instruction has yet to produce its value. The after condition
therefore makes no claim about its contents.

The materializer's [`executePhase`](../proofs/jit/CloverJIT/TransferEffect.lean)
copies from the incoming state for any `V`. For each transfer from
slice `A` to slice `B`, the same calculation applies to split points
and [edge transfers](#establishing-the-successors-entry-invariant).

```text
physical_after[storage(B)] = physical_before[storage(A)]
                           = abstract_before[A]
                           = abstract_after[B]
```

The first equality uses parallel reads and [unique destinations](#destination-uniqueness).
The second uses agreement at the source. The third is the abstract
transfer. Together with the continuing interval case, this proves
transfer preservation once. Instantiate it twice.

| Domain `V` | What a definition supplies | What agreement establishes |
|---|---|---|
| Abstract machine values | The result of the opaque instruction | Each read receives the intended value |
| `Option AllocationType` | `some` of the defining bundle's allocation type | Each read receives its declared type |

For the second instantiation, every available slice carries its bundle's
type in the abstract execution. Definitions establish this property.
Split transfers stay within a bundle and edge transfers connect matching
types, so both preserve it.

For each uninterrupted sequence, give every incoming live storage cell
the type of its supplying slice. Set the remaining cells to `none`.
Non-interference makes this typing well-defined. Before each phase,
source agreement establishes [`PhaseReads`](../proofs/jit/CloverJIT/Refinement.lean).
Transfer preservation gives agreement for the next phase. Induction
over the phases yields `TraceReads`, so the initial typing witnesses
`TypeConsistent` for the whole sequence.

### Projection through an opaque instruction

Start with agreement immediately after the incoming transfers. The
[declared timings](#immutable-allocation-input) and non-interference
protect each input through its read. For example, a Late definition
may reuse a register after an Early read. It cannot overwrite a Late
recovery input because that input occupies the register through Late.

On normal continuation, every interval reaching the next boundary
either carries a value through the instruction or starts at a result
definition. The first kind overlaps every declared write, so its
location is protected. For the second kind, the abstract and physical
executions receive the same result in their respective storage.
Together these cases establish agreement immediately before the next
transfers. On a side exit, establish agreement at each recovery read
instead.

The argument works for arbitrary result values supplied by the opaque
instruction. [Backend fidelity](#backend-fidelity-contract) justifies
using this argument for the emitted sequence.

### Reconstructing split transfers in one pass

Visit each bundle separately, scanning its slices in order. For each
slice, inspect its two optional references.

1. For an incoming point, add a transfer from its recorded source to
   this slice's assigned location. Keep the source for later destinations.
2. For an outgoing point, record this slice's assigned location as the
   source for that point.

The [source invariant](#finding-the-source-slice) guarantees that the
source is known when each destination is visited. Even an empty slice
can receive at one point and supply another. The scan needs neither
split history nor a search through the occurrence list.

### Transfer placement

A block parameter is a Late definition. The earliest legal split after
it is `Next`, the Early boundary of the block's first instruction.
The incoming edge establishes the parameter's value before that boundary.
At function entry, the ABI supplies the initial parameter locations.

**No separate entry transfer point is needed.** Publication leaves
`AllocatedBlock.entry` empty and attaches the first split transfers to
the instruction they precede. If the body is empty, the terminator is
that first instruction.

| Transfer boundary | Materializer attachment |
|---|---|
| Early of a body instruction | `instruction.before` |
| Early of the terminator | `beforeTerminator` |
| Block exit after a branch | `exit` |
| Individual successor edge | `edge.moves` |

Publication must place exactly the transfers derived for each boundary
at its [attachment](../proofs/jit/CloverJIT/Block.lean). The materializer's
[`schedule_coverage` theorem](../proofs/jit/CloverJIT/BlockProofs.lean)
then gives their execution order, including exit before the selected edge.

### Schedule validity

To apply [`materialize_sound`](../proofs/jit/CloverJIT/BlockProofs.lean),
the target supplies `ScratchSafe` and proves that interference is
reflexive. Publication must establish `ValidSchedule` for each block.
By `validSchedule_iff`, check the complete sequence at each position,
including block exit followed by each arm separately.

[`ValidSequence`](../proofs/jit/CloverJIT/InferenceProofs.lean) has two parts.

- **Type consistency.** Instantiate [transfer preservation](#transfer-preservation-over-an-arbitrary-value-domain)
  with `Option AllocationType` to establish the required source types.
- **Storage compatibility.** Across all phases, any two interfering
  storage identities mentioned by the sequence must be equal. For
  [stack accesses](#projecting-stack-locations), this rules out partial
  overlap even when the values have disjoint lifetimes.

A phase may reload a SIMD64 value and store a GPR64 value into the same
eight-byte cell. A subsequent read of that cell must then use GPR64
until another write changes its type. The [current verifier](../src/jit/allocation_verifier.cpp)
checks reads and writes in this order.

### One parallel transfer set per point

Combine the transfers from all bundles at the same block-local
boundary into **one parallel set**. Every source reads the incoming
state. All writes take effect together.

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
across the call. The [current publication path](jit-register-allocation-materialization.md#publishing-transfers-after-assignment)
first stores `x2` and then reads the new slot for the fixed copy.
Both destinations can read `x2` directly.

```text
before call    { stack[0] ← x2, x1 ← x2 }
```

### Projecting stack locations

The allocator and occurrence map retain the [stack location kind](../src/jit/physical_location.h)
for emission, diagnostics and printing. The proposed frame layout
assigns disjoint sets of signed frame offsets to incoming parameters,
locals and temporaries, outgoing call arguments and spill slots.
For any two valid stack locations in the same frame,

```text
a.kind ≠ b.kind → a.frameOffset ≠ b.frameOffset
```

Once [physical spill slots](#physical-spill-slots) are assigned, project
a stack access to its [physical byte extent](../src/jit/transfer_storage.h).
The current frame offset counts eight-byte units. Multiply it by eight
to get the starting byte offset. The allocation type supplies the access
width. The stack kind remains available for printing and plays no part
in storage identity.

The [mixed resolver](jit-register-allocation-materialization.md#storage-and-interference)
requires stack extents in one uninterrupted sequence to be identical
or disjoint.
For example, a GPR64 and a SIMD64 access at byte offset zero both name
`[0, 8)`. A SIMD128 access there names `[0, 16)`, which overlaps the
first extent without being equal to it. The sequence cannot use both
extents, even in different phases.

This strengthens the [current frame layout contract](jit-register-allocation-materialization.md#shared-frame-layout).
The [allocator tests](../tests/test_jit_register_allocator.cpp) deliberately
alias an incoming parameter and an outgoing argument at offset `4`.
That synthetic layout falls outside the proposed contract.

### Destination uniqueness

The materializer's [`ParallelTransfer` type](../proofs/jit/CloverJIT/Transfer.lean)
requires distinct destinations within each parallel set. In both cases
the destination slices overlap, so [non-interference](#state-invariants)
gives them distinct, non-aliasing locations.

- **Split transfers.** Each destination slice contributes once through
  its single incoming point. Its first interval starts at the transfer
  boundary `P` and covers `P`. A nonempty slice retains the value through
  its first use. An empty slice covers `[P, Q)` with `P < Q`. This holds
  across all bundles contributing to the same boundary.
- **Edge transfers.** Each edge contributes one transfer per successor
  parameter. The parameter definitions all cover the same entry interval,
  so they must belong to distinct slices. Repeated arguments may repeat
  a source. Different edges may write the same parameter locations
  because each edge has its own parallel set.

Removing identities preserves destination uniqueness. To show that
untouched live values survive, use the materializer's
[backwards provenance](jit-register-allocation-materialization.md#tracing-a-destination-back-to-its-origin)
to state which incoming location supplies each required outgoing value.
The materializer still composes sets from distinct points when no
instruction separates them. For example, the selected edge reads the
state produced by block exit. Each [edge transfer](#establishing-the-successors-entry-invariant)
then establishes the successor's entry invariant.

### Emitting a destructive instruction

Suppose `a` arrives in `x0` and `c` in `x1`. The boundary transfers swap
them. The assigned input locations for `b = add a, c` are therefore
`x1` and `x0`. The result is assigned `x2`.

```text
Boundary transfers    { x1 ← x0, x0 ← x1 }
Emitter               mov x2, x1
                      add x2, x0
```

The emitter's move reads `x1` after the swap. Including it in the parallel
set would read the old `x1`, which holds `c`. If the result were assigned
`x1`, the emitter would omit the move and emit only `add x1, x0`.

### Splitting after the terminator

The [scanner](../src/jit/live_range_scanner.cpp) places edge argument
uses at block exit, after the terminator. A split there reads the
source slice's location **after the branch has selected an arm**.
The split destinations supply the edge arguments. The selected edge then
reads those exit locations and supplies the successor parameters.

Suppose the branch tests `x1` and a live value arrives at exit in `x0`.
The split assigns its exit slice to `x1`. The two successors expect
the corresponding parameter in different registers.

```text
Branch         test x1
Block exit     { x1 ← x0 }
True edge      { x2 ← x1 }
False edge     { x3 ← x1 }
```

Moving the exit copy before the test of `x1` could change the chosen arm.
Combining the exit and edge writes in one parallel set would pass the
old condition to the successor. These are distinct transfer points.
The [materializer](jit-register-allocation-materialization.md#exit-and-edge-order)
composes the full exit set with each arm's own set in that order.
The true arm gets the incoming `x0` in `x1` and `x2`. The false arm
gets it in `x1` and `x3`.

**Publication keeps block exit separate from the individual edges.**
The current materializer can fold the exit transfers into each edge.
A future materializer could instead emit the common transfers once
between the comparison and the conditional branch. In this example,
once the comparison has read `x1`, the copy `x1 ← x0` can run before
the branch if the backend guarantees that the entire copy sequence
preserves the condition flags and any other state the branch reads.
This can avoid duplicating copies and creating extra edge blocks.
The allocator exposes both options without choosing a lowering.

### Establishing the successor's entry invariant

**At entry, each parameter's assigned location must hold the value
passed at its index on the selected edge.** The scan pairs argument
and parameter occurrences by edge and index. [Packing](#packing-and-assignment)
tries to merge their live ranges. The pairing survives a rejected merge
and any later split of a merged bundle.

Given those occurrence pairs, the [location map](#publishing-the-result)
is the only allocation data needed to derive edge transfers. For every
edge `e` into block `B` and every index `k`, add the following transfer
to the parallel set for `e`.

```text
location(B.parameterOccurrenceId[k]) ← location(e.argumentOccurrenceId[k])
```

After the block-exit transfers, agreement holds for every argument
because each is an Early use at exit. All copies read that same state,
including repeated arguments. [Destination uniqueness](#destination-uniqueness)
ensures that each parameter receives its argument's value. As at split
points, removing `x ← x` preserves the result because no other transfer
writes to `x`. This check uses only the assigned locations, regardless
of bundle membership or split history.

```text
entry(a, b):
    jump loop(a, b)

loop(i, j):
    jump loop(j, i)
```

Assign `a` and `i` to `x0`, and `b` and `j` to `x1`. The entry edge needs
no moves. The ranges of `i` and `j` overlap, so packing cannot merge
them for the backedge. Its two occurrence pairs require the parallel
swap `{ x0 ← x1, x1 ← x0 }`. Combining the two edges into one set
would lose which values the selected edge supplies.

The scan exposes every value live into a block through its parameters.
Agreement for those parameters therefore suffices to start the block.
Given the function entry invariant, induction over executed edges
covers backedges as well as forward edges.

### A forwarded definition across two splits

The `ForwardedDefinitionAcrossTwoSplits` [regression test](../tests/test_jit_register_allocator.cpp)
illustrates why the schedule and the occurrence lookup need a joint theorem.

```text
a = parameter      x0
                   x1 ← x0
b = guard a        x1
                   x0 ← x1
return b           x0
```

The guard reads `x1` and the return reads `x0`. Today's
[lookup](../src/jit/allocation_publication.h) defaults to the published
result of the named definition `b`, so this test needs an override to
`x0`. With [scanner aliases](#forwarding-guards), publication must still
resolve each use from its own assigned slice. If it retains the
current fallback, it must supply a binding for `b` without creating a
physical definition. Correct transfers alone cannot establish that the
emitter reads the right register.

### Physical spill slots

After deriving transfers, assign physical spill slots by size. For each
spilled slice, use its physical coverage and the size and alignment
required by its allocation type. Bundle membership plays no role.

Process the finite list of spilled slices once. Reuse a compatible slot
only if the slice's coverage is disjoint from the coverage of every
slice already assigned there. A fresh slot is always available in the
abstract frame model. Each slot has a fixed byte extent disjoint from
every other slot. **Every spill and reload accesses one whole slot.**
The slot size must equal the access width.

| Slot size | Eligible allocation types |
|---|---|
| 4 bytes | `GPR32` |
| 8 bytes | `GPR64`, `SIMD64` |
| 16 bytes | `SIMD128` |

Two accesses to the same slot therefore have identical extents. Accesses
to different slots are disjoint. The backend must guarantee the same
[storage compatibility](#schedule-validity) for fixed stack accesses,
including their interactions with spill slots.

Slot assignment preserves each slice's [physical coverage](#physical-coverage).
A slot is reserved only during the intervals of the slices assigned to
it. The allocator makes no assumption about its contents in the gaps.
When a value returns to the slot after a register slice, derive the
store from the register as usual.

Multiple destinations at the same split point already share one source.
If the source occupies `S`, the parallel set `{ x0 ← S, x1 ← S }` reads it
twice at that boundary. Neither read extends the source's coverage.
Destinations that spill need distinct slots because they overlap at
the boundary.

Slices with disjoint coverage can reuse a whole slot.
For example, at a shared boundary a reload can read a
`SIMD64` value before a store replaces it with a `GPR64` value in the
same parallel phase. The [current C++ allocator](../src/jit/register_assigner.cpp)
still gives touching intervals separate slots.

## Composing allocation and materialization

**Claim.** Given a complete assignment reached by legal steps and the
target contracts above, executing the materialized copies between opaque
instructions preserves every value required by the scanned problem.
This includes timed inputs, side-exit recovery values and successor
parameters on the selected edge.

1. Packing preserves each definition and its uses. Induction over
   [legal splits](#value-flow-through-a-split) preserves their values
   in abstract slice storage. Placement and eviction leave that
   execution unchanged.
2. Physical slot assignment preserves non-interference. The occurrence
   map therefore identifies protected storage for every read.
   [Transfer preservation](#transfer-preservation-over-an-arbitrary-value-domain)
   establishes agreement after the parallel transfers and supplies the
   incoming typing for each [valid schedule](#schedule-validity).
3. Apply [`materialize_sound`](../proofs/jit/CloverJIT/BlockProofs.lean)
   to each block. `Block.Refines` preserves the original instructions
   and routing. At each scheduled position, [`Refines.values` and
   `Refines.types`](../proofs/jit/CloverJIT/Refinement.lean) give equal
   final values and types at every program storage location and legal
   reads throughout the copy sequence. Apply this once to the complete
   sequence at that position. For a selected arm this includes both
   exit and edge transfers, even if lowering eliminates an intermediate
   copy. Scratch contents need no agreement at the end.
4. Start with agreement at function entry. Substitute the sequential
   copies for each complete sequence. The same agreement now holds
   before the next opaque instruction or at the successor's entry.
   [Instruction fidelity](#backend-fidelity-contract) and the
   [edge argument](#establishing-the-successors-entry-invariant) carry
   the induction over execution, including backedges.

On well-formed, feasible inputs, [successful allocation](#successful-allocation)
supplies the complete assignment. The connection from the scanned
problem to MachineSSA still depends on scanner correctness.

### Future optimization

Eliminating redundant stores is an independent optimization. It would
require changing the value-flow proof. If a store is omitted,
the receiving slice can no longer rely on a transfer to establish
agreement. Prove that the slot already holds the required value and
allocation type on every path reaching that point. Reusing the same
slot after a gap gives no such guarantee.

## Proof and verification boundary

These are proof sketches. The proposed theorems still need Lean proofs
and inclusion in the [axiom audit](../proofs/jit/CloverJIT/Audit.lean).

### Proof obligations

| Stage | Evidence to establish |
|---|---|
| Preparation and scanning | Normalization preserves operand timing and value dependencies. Forwarded names share a range and recovery uses retain their own timing. |
| Backend feasibility | Each supported instruction form and calling convention satisfies the fixed constraints and capacity bounds after normalization. |
| Backend fidelity | For every legal assignment the emitted sequence respects declared reads, results, recovery uses and write effects. |
| Packing | The finite merge pass establishes `Valid` for one unassigned slice per bundle. |
| Preservation | `Place` and `Split` preserve `Valid`. Each child stays within its parent's coverage. Each active point retains one source preceding all its destinations. |
| Split value flow | Each legal split preserves all occurrence values and the values supplied at existing split points in abstract storage. |
| Termination | On all well-formed inputs each step decreases the measure. A blocked decision ends the run with failure. |
| Progress | On feasible inputs each pending slice in a reachable state admits `Place` or `Split`. |
| Successful allocation | Preservation, termination and progress give a complete valid assignment for every permitted strategy on well-formed, feasible inputs. |
| Schedule validity | Establish type consistency and storage compatibility over each complete sequence, with safe scratch bindings and reflexive interference supplied by the target. |
| Frame layout | Stack kinds have disjoint offsets. [Stack extents](#projecting-stack-locations) in each uninterrupted sequence are identical or disjoint. |
| Projection at transfer boundaries | Parallel transfers establish agreement for receiving intervals and preserve it for continuing intervals. |
| Projection through instructions | Declared effects preserve agreement through each read and establish it for live-through values and results on normal continuation. |
| Publication | Each timed operand and recovery use receives its required value. Each edge establishes the successor's parameter contract. |
| Destructive instruction emission | The optional move reads the reused input after boundary transfers and preserves other inputs and live-through values. |
| Spill storage | Slot allocation terminates, preserves slice coverage and assigns disjoint slots to overlapping slices. |
| Composition | Apply block refinement at each complete scheduled position to preserve occurrence reads and successor entry agreement. |

### Local proof checks

For the isolated flexible-register model, check the three capacity bounds,
placement for any selected requirement and the local backtracking bound.
With fixed reservations in place and only minimal flexible intervals,
`3 × pending full + pending Early + pending Late` decreases because
placing a full interval can displace at most two halves. The global
measure also accounts for splits and evictions of larger slices.

### C++ correspondence

Independent strategies can legitimately choose different registers.
Replay the same packing and assignment decisions in Lean and C++.
Compare slice coverage, occurrence assignments and transfer effects.

- Include rejected steps, repeated splits and multiple evictions.
- For repeated arguments, vary the order of binary cuts while holding
  the final assignment fixed. The parallel transfers should agree.
- Check swapped loop parameters and both arms of a post-terminator
  split that overwrites the condition register.
- Check multiple reloads from one source at a split point and reuse of
  a spill slot by another value between two spills of the first value.

The existing [materializer differential tests](jit-register-allocation-materialization.md#differential-tests-for-the-materializer)
begin downstream of this comparison. Neither differential suite would
constitute a proof of C++ equivalence. The scan from MachineSSA and the
target's instruction contracts also remain separate from the allocator
theorem.
