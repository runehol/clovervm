# JIT Register Allocation

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Implemented |
| Scope | MachineSSA scanning, register allocation, publication and the interface to materialization |
| Owning layers | Target preparation, register allocator, materializer and backend |
| Validated against | `317cb402` on 2026-12-26. Reference map publication at `308bad6e` (2026-12-27) |
| Supersedes | The original register allocator design and its separate strategies and proofs document |

The [production driver](../src/jit/regalloc/allocator.cpp) turns a published
`MachineSSA` graph and backend constraints into a `Machine` graph ready for
emission. Each operand, result and temporary has a location. Explicit copies
move values between locations at instruction boundaries and on control-flow
edges. The JIT reserves space below the frame pointer only for spills and
their alignment.

| To understand | Start here |
|---|---|
| What a backend must supply | [Scan](#preparing-the-allocation-problem), [constraint normalization](#normalizing-instruction-constraints) and [feasibility](#backend-feasibility-contract) |
| How a value can change location | [Packing](#packing-live-ranges-into-bundles), [slices](#a-valid-partial-assignment) and [split examples](#split-examples) |
| Why the loop finishes | [Preservation](#preservation), [termination](#termination) and [progress](#progress-for-any-unassigned-slice) |
| How C++ chooses and applies a step | [Strategy](#allocation-strategy) and [data structures](#c-representation-and-queries) |
| How the emitter gets the right values | [Publication](#publishing-the-result), [frame layout](#managed-jit-frame), [value flow](#value-flow-in-assigned-locations) and [materialization](#materializer-contract) |
| What the proofs and tests cover | [Proof scope](#verification-and-limitations), [verification record](#verification-record) and [open work](#open-work) |

## Allocation overview

The scanner resolves forwarding aliases and produces **live ranges**. Each
has one definition and one contiguous interval. Packing starts with one
range per bundle and merges ordered lists of whole ranges. Once packing
finishes, flatten each list into an immutable **bundle** of occurrences.
A bundle can contain several definitions and disjoint intervals.
Assignment starts with one **slice** per bundle. Each slice selects
consecutive occurrences by index and can receive or supply a value at its
endpoints.

The strategy selects an unassigned slice. `Place` assigns a location and
may evict occupants with lower eviction priority. `Split` replaces the
slice with two unassigned slices. If neither step is legal for the selected
slice, the strategy reports that the constraints cannot be satisfied.

![Register allocation passes from MachineSSA through scanning, packing, placement and publication. Both call arguments receive the same incoming value from x0.](jit-register-allocation.svg)

The dashed path carries the immutable bundles directly to publication.
The two arguments share a source and a transfer boundary. Follow their
[parallel copies through materialization](jit-register-allocation-materialization.md#production-path).

[Packing](#packing-correctness) establishes `PackingCorrect` once. The
assignment loop [preserves](#preservation) `Valid` as it places and splits
slices. These two facts connect the proofs. Progress uses them to count
register demands. [Publication](#publishing-the-result) uses them to recover
value flow from the final partition without replaying the loop.

### Driver interface

Both [entry points](../src/jit/regalloc/allocator.h) require an unchanged,
published `MachineSSA` graph. Fixed cells must be identical or disjoint
within each stack area. Only the allocator creates [spill slots](#spill-slot-frame-layout).
The backend ensures that distinct areas occupy disjoint memory in each frame.

- `allocate_registers` returns `RegisterAllocation`. It owns the occurrence
  map, transfer schedule and [reference maps](jit-reference-maps.md#representation-and-ownership)
  indexed by original graph IDs. After assignment the driver constructs a
  [`FrameLayout`](../src/jit/frame_layout.h) from the incoming parameter count
  on the stack, the spill extent and the maximum outgoing stack argument
  count. The internal bundles and slices die here.
- `allocate_and_materialize` projects reference maps into the Machine
  graph, preserving unused indices and leaving MachineSSA unchanged.
  It consumes the schedule and returns
  [`RegisterAllocatedCFG`](../src/jit/emission_assignments.h). The compilation
  session owns the rebuilt graph. The result keeps `EffectiveAssignments`,
  which owns the frame layout, occurrence map and ID overlay for rebuilt
  branches. The schedule can be discarded.
- The [AArch64 constraint builder](../src/jit/aarch64_allocation_constraints.cpp)
  records both argument counts in `AllocationConstraints`. They exclude
  register arguments and alignment padding. The layout rounds the spill and
  outgoing areas independently when computing the reservation below FP.

The [driver errors](../src/jit/register_allocation_error.h) distinguish
unsupported arities (`UnsupportedEntryArity` and `UnsupportedNativeCallArity`),
an unsupported scan (`UnsupportedSnapshotConsumer`) and
a blocked assignment (`UnsatisfiableRegisterConstraints`).

### Proof boundary

Lean reasons about the **scanned problem**. It treats instructions as opaque
and takes their reads, writes and timing from the scan. The target must
satisfy the [target laws](../proofs/jit/CloverJIT/Allocation/Feasibility.lean).
In the arguments below, `a` denotes that fixed target and `s` the current
assignment over immutable bundles.

| Guarantee | Additional assumptions |
|---|---|
| Every permitted strategy terminates, including on failure | [Well-formed scan](#well-formed-allocation-problems) and correct packing |
| Every such run completes successfully | [Feasible demands](#backend-feasibility-contract) and the model's unbounded supply of spill slots |
| Published locations and transfers preserve scanned value flow | Complete valid assignment and [frame layout laws](#spill-slot-frame-layout) |

The [scanner and emitter obligations](#instruction-fidelity) connect the
model to MachineSSA and native execution. C++ also checks the finite frame
offset limit. [Differential tests](#verification-and-limitations) compare
the implementation with the model.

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

The [scanner](../src/jit/regalloc/live_range_scanner.cpp) returns a
[`ScanResult`](../src/jit/regalloc/live_range_scanner.h) containing a
[`LiveRangeScan`](../src/jit/regalloc/problem.h) and a separate table of
[estimated frequencies](#estimating-execution-frequency). The scan owns the ranges and connections.
Each range owns its occurrences. Frequencies affect strategy and eviction
weights. They play no role in well-formedness or backend feasibility.

The [C++ target](../src/jit/allocation_target.h) owns one register class
definition per class, including the ordered pool and scratch pair. Fixed
stack cells come from the scan. Frame layout supplies spill storage.

**The allocation problem is self-contained.** Packing, assignment and
transfer derivation use numerical positions and stable IDs. They can run
without a compilation session or a live control-flow graph. Publication
uses the original graph to [attach the schedule](#transfer-placement).

The target derives the register class and copy width from
[`AllocationType`](../src/jit/allocation_type.h). For example, `GPR32Raw` and
`GPR64Raw` both use the GPR class but copy four and eight bytes respectively.
`SIMD64` and `SIMD128` use the SIMD class and copy eight and sixteen bytes.
Different widths of the same physical register still interfere. A type
conversion requires an instruction.

The scanner derives the allocation type from the value representation
before packing.
`GPR64Tagged` and `GPR64Raw` share register eligibility, scratch registers
and eight-byte spill storage. They are distinct allocation types, so
packing cannot merge their ranges and a transfer cannot convert one
into the other.

### Register eligibility

**Every occurrence requiring a register accepts either one fixed register or
all ABI-allocatable registers in its class, regardless of allocation
width.** The target supplies one set of distinct physical registers per
class. For example, `GPR32Raw` and `GPR64Raw` have the same `AnyRegister`
candidates. The C++ target supplies one order per class. The
strategy chooses the probe order. The ABI excludes
reserved registers such as the x86-64 stack pointer from that set.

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

Scanning and [publication](#transfer-placement) use the same graph
traversal to number positions. It assigns consecutive pairs to block
entry, each instruction including the terminator, and block exit.
Early is even, Late is the following odd position, and Next is the next
even position. Blocks occupy disjoint ranges in this numbering.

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

The [coverage rules](../src/jit/regalloc/problem.h) give each occurrence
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
structure Occurrence (T : Target) (ty : T.AllocationType) where
  position : Position
  kind : OccurrenceKind
  anchor : OccurrenceAnchor
  requirement : LocationRequirement T ty

structure LiveRange (T : Target) where
  allocationType : T.AllocationType
  occurrences : List (Occurrence T allocationType)
```

The [eviction weight](#eviction-weight-and-transfer-cost) derives register
benefit from the requirement. Register-only requirements contribute benefit,
including fixed registers, temporaries and clobbers. Fixed stack locations
contribute none. Only `AnyLocation` carries a preference. The backend can
select `PreferRegister` when keeping a value in a register saves work.
The default is `None`. Both choices allow the same placements.

**Block membership is a scanner invariant.** The scanner guarantees that all
occurrences in a live range belong to one block. The allocator uses their
positions and the [cut bounds](#linear-splits) to keep every transfer cut
within that block. The range needs no `BlockId` field.

### Occurrence identity

The scanner gives every occurrence a unique
[`OccurrenceAnchor`](../src/jit/regalloc/problem.h). The anchor identifies
an operand, result, temporary, clobber or edge argument by its role, owner
and applicable index. A block parameter uses its defining instruction's
result anchor. The anchor remains stable through promotion, merging,
splitting and publication.

Instruction anchors use `InstructionId`. Edge argument anchors use
[`BlockEdgeId`](../src/jit/block_edge_id.h). The edge ID and argument
index identify the use even when both arms target the same block or
several arguments carry the same value.

`OccurrenceKind` explicitly describes the occurrence's role in value flow.
The scanner supplies it. Kind and position determine minimum coverage. For
example, two uses of the same value in one instruction can share a position
while their operand indices give them distinct anchors.

### Connections

Both kinds of connection give [packing](#merging-bundles) an opportunity to
merge the bundles owning their endpoints. The [Lean model](../proofs/jit/CloverJIT/Allocation/Problem.lean)
encodes the two cases directly.

```lean
inductive Connection where
  | blockEdge (edge : BlockEdgeId) (argumentIndex : Nat) (parameter : InstructionId)
  | sameAsInput (instruction : InstructionId) (operandIndex : Nat)
```

Each connection determines both anchors. The destination is always a
result. The source is an edge argument or an operand of the instruction
that defines the result. Lean and the JSON fixtures identify occurrences
by anchor. The [C++ scan](../src/jit/regalloc/problem.h) stores each
endpoint as a live range ID and an index within that range. The index
matters because the reused operand can precede later uses of the same
value. The source anchor determines the connection kind. The fixture
decoder checks the supplied kind and resolves the anchors once.
The C++ scanner also records an estimated execution
frequency on each connection when it constructs it. This guides the
[strategy](#merge-order) and has no effect on connection validity.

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

The [Lean predicates](../proofs/jit/CloverJIT/Allocation/Problem.lean)
correspond to [`well_formed`](../src/jit/regalloc/problem.cpp) in C++.
The production scanner asserts this property in debug builds.

`WellFormedRange` checks one range in isolation. It has one definition
followed by zero or more uses in nondecreasing position order. Temporaries
and clobbers have no uses. For every use `U` of the definition `D`,
`Next(D) ≤ Early(U)`. Uses may share a position. The allocation type and
each individual location requirement must be valid for the target. Joint
satisfiability belongs to [feasibility](#backend-feasibility-contract).

Three properties require the full scan.

- **Unique anchors.** Each occurrence anchor is unique across all ranges.
- **Compatible fixed cells.** Project each fixed stack occurrence to its
  byte extent using the range's allocation type. Two such extents must be
  identical or disjoint, even if the occurrences have disjoint lifetimes.
  [Feasibility](#backend-feasibility-contract) separately checks simultaneous
  demands on the same storage.
- **Valid connections.** Each [connection](#connections) resolves to
  occurrences with the required roles and timing. For both `BlockEdge` and
  `SameAsInput`, the live ranges `a` and `b` owning those occurrences must
  satisfy `a.allocationType = b.allocationType`. Their physical coverage may
  overlap. For each edge, argument uses share one exit position and map by
  index to distinct parameter definitions at one entry position. A
  `SameAsInput` pair names an Early use and a Late definition of the same
  instruction. Each result can reuse at most one input. Multiple instructions
  may reuse the same source value through their respective operand occurrences.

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

For every supplied edge binding, the scanner must follow the edge to its
actual successor and show that `binding.entryPosition = successor.start + 1`.
That is the Late position of the successor's entry pair. The scanner must
also supply every required parameter binding. These checks are independent.
A successor with no parameters needs no bindings, yet a spurious binding
could still name a parameter in another block. Publication attaches the
parallel transfers by edge ID alone.

The scanner gives every **function-entry parameter** definition a
`FixedLocation` requirement naming the register or stack location where the
ABI supplies its value. The
[AArch64 backend](../src/jit/aarch64_allocation_constraints.cpp)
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

The [backend](../src/jit/aarch64_allocation_constraints.cpp) supplies
`FixedLocation` directly on each argument use. A Late clobber of an
argument register is a separate definition.

A call passing the same value in several registers has one occurrence per
argument. [Splitting between occurrences](#linear-splits) isolates
incompatible requirements. The final assignment determines which transfers
are needed. [Publication](#publishing-the-result) derives them in the
ordinary parallel set without a separate copy phase.

### Clobbers

The backend supplies an ordered list of clobbers. Each entry names a
physical location and its allocation type. For a register or fixed stack
cell `p`, the scanner creates a **Late definition with `FixedLocation(p)`
and no uses**. Its live range covers `[L, N)`.

For example, a call may read `x1` Early and clobber it Late. The two
intervals touch, so the input can use `x1`. A Late input or a value live
across the call overlaps the definition and cannot occupy `x1`. If the call
already defines a result in a fixed register such as `x0` over the same
interval, that definition accounts for the write. The backend must exclude that
register from the clobber set. The [constraint validator](../src/jit/allocation_constraints.cpp)
rejects a collision with a fixed result. The scanner records every supplied
clobber, including registers outside the allocatable pool.

The same timing lets a call read an outgoing argument Early and reserve
its cell Late. An incoming parameter at the same offset belongs to a
different area and remains available.

The anchor pairs the instruction ID with the entry's index in the backend
list. The definition requires no emitted copy. Once isolated, it has the
highest rank as an unsplittable fixed-location slice.

### Forwarding guards

For `b = guard a`, MachineSSA keeps the name `b` so that uses relying on the
refined fact remain dependent on the guard. The guard leaves the bits of `a`
unchanged. During scanning, `b` must resolve to the live range of `a`, even
when the lifetimes of the two names overlap. Both names contribute uses to
the same definition. For example, `c = add a, b` after the guard contributes
two distinct uses to that range. This alias is resolved before packing and
requires no merge request or disjointness check.

The scanner uses forwarding metadata to resolve the alias. The guard
result contributes no occurrence. The normalized guard has these requirements.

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
assigner sees ordinary uses and definitions. The [validator](../src/jit/allocation_constraints.cpp)
and scanner use [`effective_input_timing`](../src/jit/allocation_constraints.h)
for the same clobber checks. A fixed reused input in `x0` can precede a
Late clobber of `x0`. The result accepts any register in its class, so the
emitter can copy the input into another register before the destructive
operation. A different input fixed in `x0` conflicts with that clobber
because it must remain available through Late.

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

[`Feasible a scan`](../proofs/jit/CloverJIT/Allocation/Feasibility.lean)
is a property of the normalized input before packing. The proof reuses it
throughout assignment. Production relies on backend constraint construction
to satisfy it.

Apply both checks at each instruction position, including block entry and
exit. Parameters are Late definitions with [fixed ABI locations](#instruction-fidelity)
at function entry. Edge arguments are Early uses at exit.

1. **Fixed compatibility.** Simultaneous fixed requirements must occupy
   disjoint storage. Include aliases and clobbers. A Late input cannot
   occupy a register clobbered Late, even if every other register is free.
2. **Register capacity.** For each flexible register demand, check the
   [bound for its minimum interval](#local-feasibility-in-three-bounds).
   Count every demand in its class that covers that interval, including
   repeated inputs. Reserve fixed locations throughout the interval.

Fresh spill storage follows from the [allocation model](#placing-a-spilled-slice)
for every finite assignment, independently of backend feasibility.

**Backend feasibility is independent of instruction scheduling.** For a
given instruction form, target and ABI, the timing and number of operands,
results, temporaries and clobbers determine the minimum register demand.
Scheduling can change live ranges, pressure and spill costs.

Proving feasibility for every instruction form emitted by a backend and
every supported calling convention remains a separate obligation.

### Local feasibility in three bounds

[Register classes are disjoint](#register-eligibility), so consider one
class at one instruction. Start each phase with the same ABI-allocatable
set. Reserve every fixed demand in the phases it occupies, even if its
slice is still unassigned. Let `A` and `B` be the registers left available
Early and Late respectively.

Count flexible register requirements in the scan, including temporaries.
Let `e` count Early-only intervals, `l` Late-only intervals and `f` full
intervals. The [two-address add](#destructive-inputs) contributes
`e = l = f = 1` when all three occurrences require flexible registers.
It fits two registers because the reused input and result can share one.

```text
f + e ≤ |A|
f + l ≤ |B|
f     ≤ |A ∩ B|
```

[`Feasible`](../proofs/jit/CloverJIT/Allocation/Feasibility.lean) selects
one row per flexible demand. If there are no Early-only demands, the
full-interval bound already implies the Early bound. The same holds for
Late. If there are no full demands, the last bound is automatic.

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

Two distinct simultaneous register inputs cannot fit in one register.
Splitting cannot remedy that local capacity failure.

An argument needed in a register Early and again after a call can survive
even if the call overwrites every available register. Keep the Early use
in a register and split off the continuation at the same boundary. It
can occupy a fresh spill location across the call. Only a mandatory
full-instruction register requirement contributes to `f`. Publication must
still deliver the preserved value to every later use, including recovery.

## Packing live ranges into bundles

During packing, each bundle is a nonempty **ordered list of live ranges**
of one allocation type. Lean operates on the ranges directly. C++ keeps
a vector of range IDs sorted by physical start. Merge requests rearrange
these IDs while the original occurrence vectors stay in the scan.

After the final request, [flatten each list](#finalizing-bundles) into
the representation used by assignment and publication.

```lean
structure Bundle (T : Target) where
  allocationType : T.AllocationType
  occurrences : List (Occurrence T allocationType)
```

### Well-formed bundles

For a fixed target, **`WellFormedBundle a b` means that `b` is a nonempty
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

Start each [live range](#live-ranges-from-scanning) in a singleton list.
The range already contains one definition and all its uses, including
uses through forwarding aliases. Promotion is unconditional.

In C++, number ranges in scan order. The [packing state](../src/jit/regalloc/packing.h)
uses two typed lookups.

- `range(LiveRangeId)` gives the cached half-open interval and current
  bundle ID. Only the owner changes during packing.
- `bundle(PackingBundleId)` gives the sorted range IDs. Each bundle stores them in
  an `absl::InlinedVector<LiveRangeId, 1>`, so the initial singleton needs
  no separate heap allocation.

To find the bundles for a request, look up the current owner of each
endpoint's range. The connections stay fixed throughout packing.

### Merging bundles

**Pack before splitting or assigning locations.** Process a finite sequence
of optional merge requests, skipping requests whose endpoints already belong
to the same bundle. The strategy determines the [merge order](#merge-order).

Two well-formed bundles can merge exactly when their allocation types are
identical and their physical coverage is disjoint. Their intervals need not
touch. Even unrelated ranges in different blocks can merge.

Merge the two lists in order of interval start. Check that each interval
ends at or before the start of the next. A range can fit into a gap in
the other list. If two intervals overlap, keep both original lists.
Conflicting location requirements can stay together until assignment.

In C++, use the larger bundle as the destination. If the source ends at
or before the destination starts, prepend its IDs directly. If it starts
at or after the destination ends, append them directly.

Otherwise [merge into reusable scratch storage](../src/jit/regalloc/packing.cpp).
Compare the two leading intervals. Take whichever ends at or before the
other starts. If neither does, they overlap and both inputs stay intact.
Once one vector is exhausted, append the remaining suffix and swap the
completed vector into the destination.

The source stays intact on success so the caller can update just its
owner entries. Then clear the retired slot without renumbering other bundles.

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

### Finalizing bundles

After the last merge request, [finalization](../src/jit/regalloc/packing.cpp)
skips retired slots and assigns dense `BundleId` values to the surviving
bundles in slot order. C++ uses distinct types for `PackingBundleId` and
`BundleId` because compaction can change the indices.

Concatenate the occurrence lists of each bundle's ranges in interval
order. Each occurrence gets its final index at this point. Preserve the
order within each range, including operands at the same position.

For example, merging ranges `[A, C]` with `[B]` when `B` fits in the gap
produces `[A, B, C]`. Flattening writes the definition and uses of `A`,
then those of `B`, then those of `C`. Each occurrence is written once.

**Keep every connection, including those whose merge succeeded.** While
flattening, record each range's final bundle ID and the index of its first
occurrence. Resolve both endpoints during finalization using this table.

```text
(range, index) → (finalBundle[range], beginIdx[range] + index)
```

Each [bundle](../src/jit/regalloc/packing.h) stores a flat array of
`IncidentConnection` entries. Each endpoint gets one entry containing the
other endpoint's bundle ID and occurrence index, plus the frequency. A
parameter can have several entries, one for each incoming edge. The same
representation covers endpoints that merged into one bundle. A later cut
can separate them without creating a split point.

For a bundle with `n` occurrences, `connection_offsets` has `n + 1` entries.
The entries incident to occurrences in `[i, j)` occupy the contiguous span
`[connection_offsets[i], connection_offsets[j])`. Getting this span takes
constant time even for an empty slice. Iteration visits only its entries.

Count the entries per occurrence, then take inclusive prefix sums to get
row ends. Fill the rows backwards in reverse connection order. Each end
becomes the row's starting offset and the final sentinel retains the total
entry count. This preserves scan order within each row in linear time.
The immutable index replaces the packed connection vector.

At finalization C++ also builds the [slice query tables](#constant-time-slice-creation)
once per finished bundle. Lean derives the same quantities directly from
the immutable occurrences.

### Packing correctness

**`PackingCorrect a scan bundles` relates the scan to the immutable result of
packing.** Establish it once, before creating the initial assignment.

- Every scanned occurrence appears at exactly one bundle index, with no
  extra occurrences. All fields survive unchanged, including the preference
  on an `AnyLocation` requirement. The bundle retains the live range's type.
- Each definition retains exactly its uses in order.
- Every resulting bundle satisfies
  [`WellFormedBundle`](#well-formed-bundles).

[Promotion](#promoting-live-ranges) puts each scanned range in exactly
one list. Every accepted merge preserves the collection of ranges, their
common type within each list and the ordering and disjointness of their
intervals. A skipped or rejected request leaves the lists unchanged.

Induction over requests establishes these properties for the final lists.
[Flattening](#finalizing-bundles) preserves each definition together with
exactly its uses because it concatenates whole groups. This gives
`WellFormedBundle` for each output and exact ownership of the scanned
occurrences, establishing `PackingCorrect`.

## A valid partial assignment

In [Lean](../proofs/jit/CloverJIT/Allocation/Assignment.lean) the bundle
index fixes the allocation type of every slice, including an empty slice.
Only the incoming point is stored. `Slice.outgoing` derives the other end
from the next slice.

```lean
structure Slice (T : Target) (ty : T.AllocationType) where
  beginIdx : Nat
  endIdx : Nat
  incoming : Option Position
  location : Option (Location T ty)

structure Assignment {T : Target} (bundles : Array (Bundle T)) where
  slices : (i : Fin bundles.size) → List (Slice T bundles[i].allocationType)
```

In C++, [`SliceBounds`](../src/jit/regalloc/slice_bounds.h) groups the two
occurrence indices and optional split points. These bounds and the immutable
bundle determine physical coverage and location requirements. A `Slice`
stores the bounds alongside cached properties. Its assigned location can
change without invalidating those properties.

### Ownership after packing

**Packed bundles are immutable in both Lean and C++.** After finalization,
assignment and publication use occurrence anchors and bundle indices.
After translating the connections, discard the temporary vectors, original
range IDs and range offsets. Splitting changes only which slices own the
indexed occurrences.

In Lean, `Place` and `Split` return a new `Assignment bundles` over the same
array. Only the assignment changes, so the original packing proof continues
to apply.

### Slice indices and split points

A **bundle slice** selects the half-open index range `[beginIdx, endIdx)` in
its bundle's immutable list. Indices are local to the finished bundle and
remain stable throughout assignment. The three arguments of `call(a, a, a)` have
distinct anchors and indices even though they share a program position.

A **transfer boundary** is an even numerical position allowed by the
[cut bounds](#linear-splits). A **split point** pairs a bundle with such a
boundary. It becomes active when a cut connects slices there.

- `incoming = P` identifies a **destination slice** that receives the value
  at `P`.
- `outgoing = P` identifies the **source slice** that supplies the value at
  `P`.

### Slice endpoint checks

`Valid` checks the shape of each slice using only its endpoints and, for a
nonempty slice, its first occurrence.

1. An empty slice has both an incoming and an outgoing point.
2. A nonempty slice has an incoming point **if and only if** its first
   occurrence is a use. A leading definition forbids an incoming point.

[Adjacency and ordering](#adjacency-and-ordering) separately constrain
endpoint timing and connections between slices.

### Slice grammar

The grammar below illustrates the shapes that follow from these two checks
and [`WellFormedBundle`](#well-formed-bundles). The proofs use the checks
directly.

```text
Slice = Incoming Outgoing
      | (Incoming Use+ | Def Use*) (Def Use*)* Outgoing?
```

Only `Def` and `Use` occupy indices. An [empty slice](#empty-slices) has
just the two endpoints. A nonempty slice selects consecutive occurrences
from the bundle's definition–use groups. It starts either at a definition
or partway through a group, where an incoming transfer supplies the leading
uses. Each subsequent definition starts another group. The slice can end
anywhere in its final group, including immediately after a definition.

### Adjacency and ordering

**Adjacency.** The first slice of a bundle has no incoming point. Each
C++ slice caches its outgoing point so that [coverage](#physical-coverage) and
[cut bounds](#linear-splits) can be computed locally. For consecutive
slices `A` and `B` in one bundle, the cache must satisfy

```text
A.outgoing = if A.incoming = B.incoming then none else B.incoming
```

For the last slice, take the missing successor's incoming point to be
`none`. The last slice therefore has no outgoing point. Consecutive slices
receiving at the same point share a source. A transfer between them would
incorrectly read a value that the parallel transfer has yet to deliver.

**Ordering.** For each slice in bundle order, read its incoming point if
present, followed by its selected occurrences. The resulting positions must
be nondecreasing. Outgoing points do not appear in this sequence.

| Element | Ordering position |
|---|---|
| Incoming `P` | `P` |
| Use `U` | `Early(U)` |
| Definition `D` | `Next(D)` |

A definition contributes `Next(D)` because that is when its value can
first be transferred. Physical occupancy starts at its declared phase.

**Strict endpoint ordering follows.** If `A.outgoing = some Q`, the next
slice receives at `Q`. Every occurrence in `A` therefore has ordering
position at most `Q`. If `A` receives at `P`, ordering gives `P ≤ Q` and
the cache equation excludes `P = Q`. Hence `P < Q`, including for an
[empty slice](#empty-slices).

### Slice location requirements

Each [occurrence](#live-ranges-from-scanning) carries its canonical location
requirement, either `AnyLocation`, `AnyRegister` or
[`FixedLocation`](#fixed-locations).

A slice accepts the intersection of its occurrences' requirements within
the bundle's allocation type. Incoming and outgoing split points impose
no constraints, so only the immutable occurrence list matters. The summary
discards register preferences. They affect the benefit prefix sum alone
during bundle finalization.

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

For every candidate location, the summary satisfies

```text
accepts(summary(slice), loc) ↔
  ∀ occurrence ∈ slice.occurrences, accepts(occurrence.requirement, loc)
```

Here `slice.occurrences` denotes the selected index range in the bundle.
Placement and eviction leave the summary unchanged. The
[requirement query](#constant-time-requirement-queries) computes it at
slice creation. Check interference separately at placement time.

### Physical coverage

Define physical coverage by scanning a slice's selected occurrences in
order. The [clipped view](#clipping-bundle-coverage) must give the same
set of positions.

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

**Both physical endpoints take constant time to compute.** Let `first`
and `last` denote the first and last selected occurrences of a nonempty
slice. Use the half-open endpoints of their [minimum coverage](#minimum-coverage).

```text
start = incoming if present, otherwise minimumStart(first)
end   = outgoing                         if the slice is empty
        minimumEnd(last)                 if outgoing is absent
        max(minimumEnd(last), outgoing)  otherwise
```

The [endpoint checks](#slice-endpoint-checks) supply both points for an
empty slice and a leading definition whenever there is no incoming point.
Minimum ends are nondecreasing within a range. Uses follow the defining
instruction, and Early uses precede Late uses at the same instruction.
Successive ranges have ordered, disjoint intervals. Thus only the outgoing
point can extend coverage beyond the last occurrence's minimum end.
Taking the maximum also keeps a retained use covered beyond an Early cut.

### Storage interference and slice conflicts

Reuse the materializer's target-supplied
[`Interference` predicate](../proofs/jit/CloverJIT/Transfer.lean). It
compares storage identities. The allocator adds the time at which each slice
occupies its storage.

```text
conflicts(a, b) =
    overlaps(coverage(a), coverage(b)) ∧ interferes(storage(a), storage(b))
```

In Lean, before [frame layout](#spill-slot-frame-layout), use the target predicate
for registers and fixed stack extents. Register accesses of different widths
still name the same underlying register. Extend the predicate to spill slots
by comparing slot IDs. An ID includes its size class and index. A spill slot
never interferes with a register or fixed stack extent. After layout, use
the target predicate on physical storage throughout.

### State invariants

**`s.Valid a` relates the immutable bundles to the current assignment
`s`**, including unassigned slices. The following sketches leave the fixed
target implicit in location and interference checks.

1. For each bundle `b`, `s.slices b` partitions its occurrence list in
   order. The first index is zero, adjacent indices meet and the final index
   is the list length. Each slice satisfies `beginIdx ≤ endIdx`.
2. Each slice satisfies the two [endpoint checks](#slice-endpoint-checks).
   Each incoming point names an even position in its own bundle.
3. Each assigned slice satisfies its location requirements and target
   restrictions.
4. Distinct assigned slices must be
   [conflict-free](#storage-interference-and-slice-conflicts). Apply the
   same check to temporaries, clobbers and spill storage, including when
   both slices belong to the same bundle.
5. Each bundle satisfies [adjacency and ordering](#adjacency-and-ordering).

Two uses in one unassigned slice can require different fixed registers. The
slice is valid but cannot be placed as a unit.
The [strategy](../src/jit/regalloc/split_strategy.cpp)
uses the same `Split` operation for incompatible constraints and register
pressure.

### Initial state after packing

For a bundle `b` with `n` occurrences, initialize `s.slices b` with one
unassigned slice `[0, n)` and no endpoints.
[`WellFormedBundle a b`](#well-formed-bundles) gives `n > 0` and a leading
definition, so the absence of an incoming point satisfies the
[endpoint checks](#slice-endpoint-checks). Within a group, `WellFormedRange`
gives `Next(D) ≤ Early(U)` and orders the uses. Between groups, disjoint
coverage puts the next definition after the preceding group's occurrences.
The sole slice has no successor, so its outgoing cache is correctly empty.
Ordering holds and no locations are assigned. This establishes `s.Valid a`.

## Properties of a valid partition

Two facts about any [valid assignment](#state-invariants) connect
assignment to the input. Occurrence ownership lets us count demands for
[progress](#progress-for-any-unassigned-slice). Interval structure lets us
prove [physical agreement](#value-flow-in-assigned-locations).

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

By the [endpoint checks](#slice-endpoint-checks), the first interval
starts with exactly one of an incoming transfer or a definition. Each
later interval starts at a definition by the
[coverage rules](#physical-coverage). Thus each interval has exactly one
initializing event. Only the last interval can supply an outgoing transfer.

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

## Assignment steps

The [assignment loop](../src/jit/regalloc/assignment.cpp) permits two
operations on an unassigned slice.

| Step | Required evidence | Effect |
|---|---|---|
| `Place(sl, location)` | The location satisfies all requirements of `sl`, respects target restrictions and has only conflicts with strictly lower eviction priority | Unassign exactly those occupants and assign `sl` to the location in one step |
| `Split(sl, cut)` | The index and any required transfer point satisfy the [cut rules](#linear-splits) | Replace `sl` with an unassigned prefix and suffix in the same bundle |

`Place` evicts all conflicting slices and assigns the selected slice
atomically. A separate eviction step could repeatedly undo and restore the
same assignment.

### Spill eligibility

A slice accepts a fresh spill slot exactly when its
[requirement summary](#slice-location-requirements) is `AnyLocation`.
This includes every empty slice. Endpoints impose no location requirements.
A fixed stack location permits only that particular cell. Preparation
expresses recovery restrictions on the relevant occurrences.

### Placing a spilled slice

**Lean's `Place` assigns a spill slot ID directly.** The model provides an
unbounded supply of slots per size class. The [target](../proofs/jit/CloverJIT/Transfer.lean)
gives each allocation type a byte width. Both fresh slot creation and
placement use that width as the slot size. Frame padding leaves the size
class unchanged.

| Slot size | Eligible allocation types |
|---|---|
| 4 bytes | `GPR32Raw` |
| 8 bytes | `GPR64Raw`, `GPR64Tagged`, `SIMD64` |
| 16 bytes | `SIMD128` |

Use the same interference and eviction rules as for a register. Check the
slice's [physical coverage](#physical-coverage) against all occupied
intervals of the slot, preserving gaps. Touching intervals are disjoint.
If any intervals overlap, `Place` must evict every conflicting owner in
the same step. Each must have strictly lower eviction priority.

`Place` accepts an eligible existing slot or the next index in the
requested size class. Each class starts at zero and advances independently.
Lean computes the next index as one past the largest assigned index in
that class, or zero if none exists. Even when placement evicts the last
occupant of a slot, the incoming slice takes that slot in the same step.
Only unassigned slices can split. Every created slot therefore remains
in use, so Lean and the append-only C++ offset vector agree on the next ID.

The C++ allocator applies [frame layout](#spill-slot-frame-layout)
when it creates a slot. Reuse selects the existing physical location.

### Linear splits

Choose an index `k` in a slice `[i, j)`, allowing `i ≤ k ≤ j`. Replace that
slice in the assignment with two unassigned slices `[i, k)` and `[k, j)`, in
that order. All other slices keep their indices and assignments.

**Between independent values.** If `i < k < j` and occurrence `k` is a
definition, cut without a transfer. The right child starts at that
definition with no incoming point. This includes separating a reused input
from its result. The [emitter](#emitting-a-destructive-instruction) still
handles any necessary move.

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

For a legal cut at index `k`, [`split_bounds`](../src/jit/regalloc/split.cpp)
derives both children from the parent and the cut alone. Start with the
parent's outer endpoints and drop any outgoing point equal to the child's
incoming point.

```text
Parent A   [i, j)    incoming A.incoming    outgoing A.outgoing
Left   B   [i, k)    incoming A.incoming    outgoing cut.transfer
Right  C   [k, j)    incoming cut.transfer  outgoing A.outgoing

if B.incoming = B.outgoing then B.outgoing := none
if C.incoming = C.outgoing then C.outgoing := none
```

Before an independent definition, `cut.transfer` is absent. For a transfer
at `R`, if `A` already receives at `R`, both children receive from the same
source. If `A` supplies `R`, then `B` supplies both `C` and the old receivers.

**Why the successor lookup can be omitted.** For `B`, this is exactly the
[adjacency equation](#adjacency-and-ordering). For `C`, the parent's cached
outgoing point equals the old successor's incoming point except when both
`A` and its successor receive at the same `P`. Then the cache is empty.
Ordering puts every occurrence of `A` at ordering position `P`. The slice
starts with a use, and a later definition would have `Next > P` by
disjointness of live ranges. So all its occurrences are uses. The strict
outer bounds exclude either outer cut, leaving only interior cuts at `P`.
Thus `C` also receives at `P` and its outgoing point must remain empty.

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

### Constant-time splittability

For a valid slice, compute `n = endIdx − beginIdx`. Let `P` and `Q` denote
its incoming and outgoing points when present. The
[endpoint checks](#slice-endpoint-checks) require both endpoints for an empty slice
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
cache the [eviction rank](#eviction-priority) when creating the initial slice
and each child of a split. Placement and eviction leave the indices,
endpoints and immutable occurrences unchanged, so the rank stays valid.

### Corollary of the splittability predicate

**Every nonempty unsplittable slice has exactly one occurrence and
minimum physical coverage.** Negate the
[constant-time splittability predicate](#constant-time-splittability).
Two or more occurrences always permit a cut. For the sole remaining
occurrence, consider its kind.

- **Definition `D`.** The [endpoint checks](#slice-endpoint-checks) exclude an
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

### Eviction priority

Compare eviction priorities lexicographically, with structural rank first. A
placement may evict occupants only if **every** conflict has strictly
lower eviction priority than the selected slice. Ties forbid eviction.
This rule applies to registers, fixed stack cells and
[spill slots](#placing-a-spilled-slice).

```text
evictionPriority(slice) = (structuralRank(slice), evictionWeight(slice))
```

| Rank | Slice | Weight |
|---|---|---|
| 3 | Unsplittable fixed location | 0 |
| 2 | Unsplittable flexible register covering both phases | 0 |
| 1 | Unsplittable flexible register covering one phase | 0 |
| 0 | Splittable or freely spillable | [Register benefit per unit of coverage](#eviction-weight-and-transfer-cost) |

**Calculate eviction priority once when creating a slice.** Its indices
and endpoints determine its occurrences, splittability and physical
coverage. The requirements and estimated frequencies stay
fixed for the allocation run. None of these inputs depends on the
assigned location.

Placement and eviction preserve eviction priority. A split replaces the
parent with two children and computes eviction priority only for those
children.

A hot splittable slice can evict a colder splittable slice without first
splitting itself. Structural rank takes precedence, so the
[progress argument](#progress-for-any-unassigned-slice) still applies.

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

### Strategy interface

After packing, `select` chooses any pending slice. For that slice, `choose`
must produce a permitted step or rule out every step. The
[concrete policy](#allocation-strategy) can change independently of the
proofs of preservation, termination and progress.

In [Lean](../proofs/jit/CloverJIT/Allocation/Strategy.lean), a
`PermittedStep` carries an executable action, the successor assignment
and a proof that applying the action produces that successor. A
`Decision` contains either this step or evidence that no such step exists.

```lean
structure Strategy (a : AllocationTarget T) (w : Weight T) (bs : Array (Bundle T)) where
  wellFormed : ∀ b ∈ bs, WellFormedBundle a b
  select : (s : Assignment bs) → s.Valid a → s.Unfinished → {sl // s.Unassigned sl}
  choose : (s : Assignment bs) → s.Valid a → (sl : SliceId bs.size) →
    s.Unassigned sl → Decision a w s sl
```

[Packing correctness](#packing-correctness) supplies `wellFormed` once.
Both methods can reuse it because the bundles are immutable.

[Initialization](#initial-state-after-packing) and [preservation](#preservation)
supply `Valid` to both methods. Both must terminate. A `blocked` decision
rules out every permitted step for the selected slice. Exhausting preferred
candidates alone cannot justify it. The strategy can consult costs such as
block frequencies without adding them to `WellFormed`.

**Establishing `blocked` requires only a finite search.** The
[splittability test](#constant-time-splittability) decides whether a legal
cut exists. If the slice [permits spilling](#spill-eligibility), a fresh
slot always suffices. Neither case can yield `blocked`.

Otherwise the slice has [exactly one occurrence](#corollary-of-the-splittability-predicate).
Its candidates are one fixed location or all ABI-allocatable registers of
its class. To justify `blocked`, show that each candidate has at least one
conflicting occupant whose [eviction priority](#eviction-priority) is at least that
of the selected slice. Both the candidate set and the assignment are finite.

Any fallback after trying preferred choices belongs inside `choose`.
The allocator needs no separate search procedure.

## Split examples

The index determines which occurrences stay together. A transfer point
determines when the value is copied. The two choices can vary independently
within the [cut bounds](#linear-splits).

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

## Preservation

Starting from the [initial assignment](#initial-state-after-packing), each
permitted step must preserve [`Valid`](#state-invariants), even on
infeasible input.

The [step preservation proof](../proofs/jit/CloverJIT/Allocation/StrategyProofs.lean)
uses the [bundle facts](#packing-correctness) established once during
packing. The input and output assignments share the same immutable bundle
array. Preservation needs no scan or live range identities.

`Place` leaves the partition and endpoints unchanged. The selected location
meets the slice's requirements and every conflicting occupant loses its
assignment in the same step, including when the location is a spill slot.

**Preservation for `Split` is entirely structural.** The parent and both
children are unassigned. Every assigned slice keeps its location and
coverage, so location legality and non-interference are unchanged. The
proof checks only the index partition, endpoint checks, endpoint timing,
adjacency and ordering. A later `Place` checks conflicts using the selected
child's own coverage.

### Preserving the partition

Replacing `[i, j)` by `[i, k)` and `[k, j)` preserves the partition even
when one or both index ranges are empty. Every occurrence index still
belongs to exactly one slice.

### Endpoint compatibility

Check each child against the [two endpoint checks](#slice-endpoint-checks).
A nonempty left child keeps the parent's first occurrence and incoming
field. A nonempty right child starts at the cut index `k`. If occurrence
`k` is a definition, the cut introduces no incoming point. If it is a use,
the right child receives at `R`, including when the cut reuses a point.

For an empty child, the strict [cut bounds](#linear-splits) ensure the
[cache equation](#adjacency-and-ordering) retains the required outgoing
point.

- At `k = i`, the left child receives at `P < R`. Its successor receives
  at `R`, so the left child supplies `R`.
- At `k = j`, the parent supplies `Q > R`. Its successor therefore receives
  at `Q`. The right child receives at `R` and supplies `Q`.

Both arguments apply when the parent is empty.

### Preserving adjacency and ordering

```text
Before    X | A     | Y
After     X | B | C | Y
```

**Adjacency.** The [split operation](#updating-split-points) gives both
children the caches required by their new neighbors. Since `B` inherits
`A.incoming`, the cache of `X` stays correct. If `X` is absent, `B` inherits
the absent incoming point of the first slice. No other cache changes.

**Ordering.** A cut before a definition leaves the ordered sequence
unchanged. A transfer cut inserts exactly one incoming point `R`.

```text
Before    A.incoming   left occurrences      right occurrences
After     A.incoming   left occurrences   R  right occurrences
```

At an interior index the [cut bounds](#linear-splits) put `R` between the
two adjacent occurrences. At the left end the lower bound uses the parent's
incoming point. At the right end the upper bound uses the next slice's
incoming point, available as the parent's cached outgoing point. Thus the
insertion preserves ordering even when both occurrence lists are empty.

## Termination

Packing processes a finite sequence of merge requests. During assignment,
eviction can undo placements, but no step can undo a split.

### Bounding splits per bundle

Fix a bundle `b`. Let `O(b)` be its immutable occurrence count, `T(b)` the
number of even positions from zero through its greatest occurrence position
and `S(b)` its current slice count.

Classify slices by their index ranges.

1. **Nonempty slices.** Count each by its first occurrence index. The
   [index partition](#state-invariants) makes these indices distinct, so
   there are at most `O(b)` nonempty slices.
2. **Empty slices.** Count each by its incoming point. For any two empty
   slices in bundle order, [endpoint ordering](#adjacency-and-ordering)
   gives `P₁ < Q₁ ≤ P₂ < Q₂`. Their incoming points are therefore distinct.
   The last slice has no outgoing point, so it is nonempty. Every empty
   slice precedes the final occurrence. Its incoming point is even and
   strictly earlier than that occurrence's ordering bound, which is either
   `Early` or `Next`. Thus it lies among the `T(b)` positions even when
   the final occurrence is a definition. There are at most `T(b)` empty
   slices.

```text
S(b) ≤ O(b) + T(b)
budget(b) = O(b) + T(b) − S(b)
```

The bound uses the index partition, incoming points and the derived
endpoint order within each bundle. [Transfer reconstruction](#finding-the-source-slice)
uses source uniqueness separately.

### Bounding 32-bit indices

The scanner can bound storage more tightly than the termination proof
requires. Let `O` count all occurrences and `C` sum the lengths of the
scanned live ranges. Overlapping ranges contribute separately. Gaps
between ranges contribute nothing.

An empty slice with incoming point `P` has a supplying definition before
`P` and a use at or after `P`. Its range therefore covers both `P − 1`
and `P`. Successive empty slices in a bundle have incoming points at
least two positions apart. The defining anchor distinguishes positions
charged to different ranges. Thus at most `C / 2` slices are empty.
[Lean proves](../proofs/jit/CloverJIT/Allocation/IndexBoundProofs.lean)
that the total active slice count `S` satisfies `2S ≤ 2O + C`.

With `B` initial bundles, each split appends two children and retires
one parent. The slice vector therefore holds `B + 2(S − B) = 2S − B`
entries. The [scanner](../src/jit/regalloc/live_range_scanner.cpp)
checks [`2O + C ≤ 2^32`](../src/jit/regalloc/problem.cpp) before
connecting edges. This also bounds the number of ranges, bundles and
occurrences. Every connection has a distinct source occurrence, so there
are at most `2O` incident entries, strictly fewer than `2^32` for a
nonempty scan. The scanner checks live range IDs separately because it
uses them while constructing the ranges.

### Global termination measure

Use the lexicographic order on a pair of natural numbers.

```text
(remainingSplitBudget, pendingBits)
```

The first component sums the [split budgets](#bounding-splits-per-bundle).
For the second, order **all** slices by decreasing
[eviction priority](#eviction-priority), breaking ties by bundle index
and then by position in the bundle's slice list. Write `1` for each
unassigned slice and `0` for each assigned slice. Interpret these bits as
a binary number, most significant bit first. The empty list gives zero.

- `Split` adds one slice to the partition, decreasing the remaining budget
  by one. The new bit count and ordering do not matter.
- `Place` preserves the partition and all eviction priorities, so each slice keeps
  its bit position. The selected slice changes from `1` to `0`. Only
  occupants with strictly lower eviction priority can be evicted, so every change from
  `0` to `1` occurs to its right. Clearing a bit of value `2^k` outweighs
  even setting all lower bits, whose values sum to `2^k − 1`.

For example, suppose four rank-0 slices have weights 100, 80, 60 and 40
in that order. Placing the second slice evicts the last two.

```text
Before    0100    (12, 4)
After     0011    (12, 3)
```

The measure decreases even though the number of pending slices grows.
Every step strictly decreases the pair, so no run can continue indefinitely.
A `blocked` decision ends the run immediately.

The bit order exists only in the proof. The implementation need not build
the number or follow this order when [selecting a slice](#slice-selection).

## Progress for any unassigned slice

**Every unassigned slice in any valid partial assignment is placeable or
splittable**, given a correct packing of a well-formed, feasible problem.

[`Assignment.progress`](../proofs/jit/CloverJIT/Allocation/Completion.lean)
uses the reference strategy's probe as a witness. If the probe fails,
its completeness lemma identifies a single register or fixed demand at
minimum coverage. The placement argument below rules out that failure.

The proof uses `s.Valid a` to reason about the current partition and its assigned locations.
`PackingCorrect` connects the slices' occurrences to the demands counted
by `Feasible a scan`. The argument is independent of prior allocation decisions.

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

Suppose every occurrence permits arbitrary spill storage. A finite
assignment uses only finitely many slot IDs. Each size class has an
unbounded supply, so the next index in the required class is fresh. The new
slot conflicts with no assigned location, and `Place` needs no eviction.
This also covers an empty slice.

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

The same argument applies to a fixed stack cell. Suppose A has a fixed
use of that cell and stays there until a later flexible use. B requires
the cell between those uses. B can evict A because A can split. The
stack location kind has no effect on eviction permission.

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

The [capacity check](#local-feasibility-in-three-bounds) for the selected demand gives
`demand(M) ≤ |candidates(M)|`. By [register eligibility](#register-eligibility),
the selected occurrence accepts every candidate.

**Every non-evictable blocker on a candidate covers all of `M`.** Fixed
demands have already been excluded. Splittable and freely spillable slices
have lower [rank](#eviction-priority). A remaining blocker must overlap the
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

## Allocation strategy

This policy chooses among [legal merges](#merging-bundles) and
[permitted steps](#strategy-interface). The correctness arguments above
apply independently of these cost estimates.

| Decision | What the strategy selects |
|---|---|
| Packing | Which [merge requests to try first](#merge-order) |
| Slice | Which [unassigned slice to consider next](#slice-selection) |
| Placement | Whether to place the slice and which legal location to use, including any evictions |
| Split | If splitting, which occurrence index and, when required, which transfer point to use |

Packing finishes before assignment begins. During assignment, allocation priority
determines which slice gets a turn. Eviction priority determines which
occupants it can displace. Neither determines which register to try first.

### Estimating execution frequency

The [bytecode translator](../src/jit/core_bytecode_translator.cpp) walks
blocks backwards. The last loop jump to a header opens its interval and
the header closes it. Both endpoints count. Multiple jumps to one header,
as in a short-circuit condition, contribute one level of nesting.

The [frequency estimate](../src/jit/regalloc/frequency.h) starts at one and multiplies
by ten for each level of loop nesting, up to depth nine. Instructions
inherit their block's frequency. An edge takes the lower frequency of
its source and destination.

```text
blockFrequency(B)    = 10 ^ min(loopDepth(B), 9)
edgeFrequency(A → B) = min(blockFrequency(A), blockFrequency(B))
```

During numbering, record each block's starting position and estimated
frequency in a sorted vector. Coalesce adjacent blocks with equal
frequency. A binary search for the last start at or before a position
gives its frequency, including at split points with no occurrence.
The vector stays separate from `LiveRangeScan`. It supplies occurrence
benefits and split-point costs. The live-range scanner already knows the
blocks when it constructs each connection. For a `BlockEdge` it records
the lower of the argument and parameter block frequencies. For
`SameAsInput` it records the instruction's block frequency.

The [differential decoder](../tests/allocation_differential/format.cpp)
reconstructs these estimates from the fixture's frequency intervals.
Taking the minimum at both endpoint positions works for both kinds of
connection because a reused input and its result occupy the same instruction.

The [Lean reference calculation](../proofs/jit/CloverJIT/Allocation/Frequency.lean)
sums frequencies for beneficial occurrences directly. C++ passes the frequency table to
[`finalize`](../src/jit/regalloc/packing.cpp) and caches the current
frequency and the next interval boundary for each bundle. Occurrences are
ordered, so only a beneficial occurrence at or beyond that boundary needs a
binary search. Search the remaining entries to skip intervening blocks.
Each slice then computes its benefit by subtraction.

Below the depth cap, entry and exit usually cost less than a backedge.
An edge directly between sibling loops can receive too much weight because
the estimate uses only the depths of its endpoints.

### Merge order

Before [packing](../src/jit/regalloc/packing.cpp), the production strategy
stable-sorts the scan's connection vector in place by decreasing frequency.
Both connection kinds compete in one order. Ties retain scanner order.
The differential runner skips this sort because fixtures specify the merge
order for both implementations.

Visit each connection once and [attempt to merge](#merging-bundles) the
current bundles of its endpoints. Keep the order fixed as bundles merge.
Finalization retains the frequency at both endpoints, including successful
merges. Assignment reuses it for
[placement preferences](#placement-preferences) and cut costs.

### Eviction weight and transfer cost

**Eviction weight** at rank 0 measures the frequency-weighted intrinsic
register benefit per unit of [physical coverage](#physical-coverage).

```text
benefit(slice)  = Σ frequency(o) for o in slice where o.benefitsFromRegister
weight(slice)   = min(UINT64_MAX, (1024 × benefit(slice)) div coverageLength(slice))
```

Only the numerator uses estimated execution frequencies. The denominator
sums unweighted interval lengths, excluding gaps. The immutable bundle
provides [both quantities in constant time](#constant-time-coverage-length-and-register-benefit).

Compute the weight once at slice creation. Widen the exact slice benefit
to an unsigned 128-bit integer before multiplying by 1024. Divide by the
positive coverage length, rounding down, then saturate the quotient to
`uint64_t`. Comparing stored integers gives a stable, transitive eviction
order. Rounding can give a positive benefit zero weight, so use the
unscaled benefit for [zero-benefit decisions](#choosing-a-step).

The AArch64 backend prefers a register for the previous frame pointer
read by `Return`, since this saves a load. Recovery inputs have no
preference because stack residency costs nothing on the normal path.
An empty slice has no occurrences and therefore has zero weight.

**Transfer cost** guides the choice among legal placements. Estimate the
incoming and outgoing transfers for each candidate using the current
locations of connected slices. These costs can change after any placement
or eviction, so they do not contribute to eviction weight.

For example, consider an empty slice `B` between two assigned slices.

| Assignments | Place `B` in `x0` | Place `B` in spill slot `S0` |
|---|---|---|
| `x0 → B → x0` | No moves | Store, then reload |
| `S0 → B → S0` | Reload, then store | No moves |

The slice has weight zero in both cases. Its preferred location changes.

### Slice selection

At each iteration, `select` takes an unassigned slice from the first
nonempty group in this order.

1. **Unsplittable fixed-location slices.** These have structural rank 3.
   Place them first so later probes see clobbers and other mandatory
   assignments. Once placed, no slice can evict them.
2. **All remaining slices except those deferred below.** Select by
   decreasing [physical coverage](#physical-coverage). Sum the lengths of
   the slice's intervals, excluding gaps. This gives larger slices first
   choice while more locations are available.
3. **Freely spillable slices with zero intrinsic register benefit.** These
   include empty slices. They can use spare registers or spill slots as
   guided by transfer cost.

Apply the same order to children of a split and to evicted slices. A newly
isolated rank-3 child immediately joins the first group.

The C++ allocator computes allocation priority once at slice creation.
Each entry in the pending binary heap caches that priority alongside the
slice ID. The smallest ID wins ties within a group after comparing coverage
in the normal group. Heap comparisons need no access to the slice vector.

The strategy owns the queue for the duration of `run_strategy()`. It builds the
heap from active unassigned slices and pops one slice per decision. After a split
it enqueues both children. After an eviction it enqueues each victim returned
by `place()`. Between decisions the heap contains every active unassigned
slice exactly once.

An empty heap ends the production loop. Explicit fixture actions call
the same mechanisms without a heap. The differential runner publishes
only if every active slice in the report has a location. At that point
`assign()` starts with an empty heap and takes no further steps.

### Choosing a step

The [C++ assignment loop](../src/jit/regalloc/assignment.cpp) chooses a
step for the selected slice. Selection updates only search
scratch and conflict marks. The decision holds no references to slices or
occupancy. Discard the saved probes before applying any decision. A
`FreshSpill` decision grows the frame only during application.
A blocked slice remains unassigned.

Check the [requirement summary](#slice-location-requirements) first.
`Incompatible` admits no placement. Go directly to a
[constraint-driven split](#constraint-driven-splits). Otherwise try the
following steps in order.

1. **Place without eviction.** For a fixed requirement, probe only the
   required register or fixed stack cell. Otherwise probe eligible
   registers. For a freely spillable slice with zero intrinsic benefit,
   include existing spill slots of the right size class. Take the first
   conflict-free candidate in [preference order](#placement-preferences).
   If none is free, **place a freely spillable slice with zero intrinsic
   benefit in a fresh spill slot immediately**. Its eviction priority is `(0, 0)`,
   so it cannot evict any occupant. This includes every empty slice.
2. **Evict and place.** If a candidate permits eviction, use the
   [eviction tie-breaks](#choosing-evictions). The displaced slices return
   to the queue.
3. **Spill or split.** If the slice is [freely spillable](#spill-eligibility)
   and unsplittable,
   [choose a spill slot](#spill-slot-selection).
   Otherwise take a [pressure-driven split](#pressure-driven-splits) if
   possible. If neither action is legal, return [`blocked`](#strategy-interface).

Use the unscaled benefit for the shortcut in step 1. A positive benefit
can round down to zero [eviction weight](#eviction-weight-and-transfer-cost).
Such a slice may still benefit from splitting to keep part of its lifetime
in a register.

### Placement preferences

**Accumulate benefits for registers and spill slots in one traversal.**
Visit the slice's split points and [incident entries](#finalizing-bundles).
An internal connection appears twice, but both endpoints belong to the
unassigned slice and contribute nothing. For each external move, if the other
endpoint is assigned, add the move's estimated execution frequency to the
benefit of that location. Unassigned endpoints contribute nothing.
For `BlockEdge` and `SameAsInput`,
[look up the other occurrence](#looking-up-an-occurrence-during-assignment)
in its bundle's slice vector.

Probe eligible locations with positive move benefit first, in descending
benefit order. Among zero-benefit locations, try those with no new
[preservation cost](#preserving-callee-saved-registers) first.
Prefer a register over a spill slot when both benefit and cost tie. Break ties among
registers using the [register probe order](#register-probe-order) and
among [spill slots](#spill-slot-selection) by lowest slot ID.

| Connection | Match the location of | Frequency to use |
|---|---|---|
| Split point | The incoming source or an outgoing destination | Containing block |
| Block edge | The corresponding argument or successor parameter | That edge |
| [`SameAsInput`](#emitting-a-destructive-instruction) | The reused input or result | Destructive instruction |

Suppose a block parameter receives an argument in `x0` on an edge taken
100 times and in `x1` on two edges taken 70 and 60 times. Probe `x1`
first. It saves an estimated 130 moves, compared with 100 for `x0`.

For the empty slice in `S0 → B → S0`, reusing an available `S0` eliminates
both transfers, so it wins over a free register when either transfer has
positive estimated frequency.

The [C++ collector](../src/jit/regalloc/preferences.cpp) reuses one
`absl::InlinedVector<PlacementPreference, 4>` for registers and stack slots.
Clear it for each decision. Add each contribution to the matching physical
location by linear search, appending a new entry on the first contribution.
Four entries fit inline. The vector can grow for larger joins.

For split endpoints, locate the selected slice once in the ordered partition.
Walk back past any other receivers at the incoming point to find the common
source. Walk forward over all receivers at the outgoing point. Each transfer
contributes separately, even when both endpoints favor the same location.

Recompute these benefits at placement time. They affect probe order only.
The usual placement and [eviction rules](#eviction-priority) still apply.

For example, in `A @ x0 → B → C @ x0`, placing `B` in `x0` eliminates
both moves if the slices only touch. If `A` retains an
[Early use](#values-that-survive-an-instruction) at the first split point,
its coverage overlaps `B`'s. The ordinary
[interference check](#storage-interference-and-slice-conflicts) rules out
keeping both in `x0`.

### Preserving callee-saved registers

The [AArch64 target](../src/jit/aarch64_allocation_constraints.cpp)
deliberately models the first use of a callee-saved register as a cost
in anticipation of future calling conventions. The current
[`preserve_none` entry path](../src/jit/aarch64_jit_entry.S) has no
occupancy-driven save or restore step. The heuristic conservatively counts
any occupancy, including clobbers, temporaries and fixed inputs.

The backend supplies a `RegisterSet` of allocatable registers requiring
preservation in each [register class](../src/jit/physical_register.h).
Charge the same one-time cost for each such register whose **entire**
occupancy vector is empty. A register occupied elsewhere in the function
already incurs that cost, even if it is free throughout the selected slice.
Caller-saved registers and stack slots incur no register preservation cost.

Once a register becomes occupied, it stays occupied. A successful `Place`
installs the incoming slice even when it evicts every previous occupant.
`Split` only replaces an unassigned slice. Thus the first placement pays
the cost once per function. No separate record of previously used registers
is needed.

Every positive move benefit comes from an already assigned neighbor, so
the corresponding register is already occupied. The cost can therefore
only lower the score of a register with zero move benefit. It affects
probe order alone. Eligibility and eviction priority stay unchanged.

### Register probe order

For a flexible register choice, [build the probe order](../src/jit/regalloc/probe_order.cpp)
from the target's allocation order, the current occupancy and the collected
preferences. Ignore preferences outside this register pool. A fixed
requirement bypasses this ordering.

1. Sort positive register preferences together with eligible positive
   spill-slot preferences, highest benefit first. At each benefit, the
   registers form a rotation group followed by spill slots in slot ID order.
2. Collect the remaining registers that incur no new preservation cost in
   one group. This includes already occupied callee-saved registers.
3. For deferred slices, visit the remaining existing spill slots in
   increasing slot ID order.
4. Collect the remaining unused registers requiring preservation in the
   last group. Even these registers precede allocating a fresh spill slot.

Within each register group, start with the backend's allocation order. The strategy
uses a single `uint64_t` counter starting at zero per allocation run. Rotate
each nonempty group independently using the same counter, then advance it
once per allocation decision regardless of the outcome.

```text
offset = rotation_counter % group_size
```

For groups of three and two registers, the starting offsets over six
decisions are `0 1 2 0 1 2` and `0 1 0 1 0 1`. Rotating the entire pool
before skipping lower-priority registers would favor the first register in
the preferred group. The counter belongs to the strategy and plays no role
in eviction priority or termination.

### Spill-slot selection

Only slots reached by the [placement traversal](#placement-preferences)
can have positive benefit. The [spill region](../src/jit/regalloc/spill_region.h)
stores strictly decreasing frame offsets within each size class. Binary
search checks membership, and the larger offset wins a slot ID tie-break.
Fixed stack cells never enter the spill-slot order.

For deferred slices, [`ProbeOrder::next`](../src/jit/regalloc/probe_order.cpp)
enumerates zero-benefit slots lazily, skipping those already offered in
the positive preferences. Stop at the first free candidate. Exhaust the
entire order, including unused callee-saved registers, before growing the
frame. Other flexible slices probe registers alone at this stage.

When an unsplittable, freely spillable slice with positive benefit fails
eviction, [search only spill slots](../src/jit/regalloc/placement_search.cpp).
Reuse the collected preferences to probe eligible slots by descending
move benefit, then try the remaining slots by increasing ID. Deferred
slices already exhausted those slots and go directly to fresh storage.
A fresh offset outside the frame displacement range is a layout failure,
distinct from a blocked allocation.

### Choosing evictions

The production strategy considers eviction for registers and required
fixed locations. When choosing an ordinary spill slot, it prefers a free
slot and allocates a fresh one if necessary. This is a strategy choice.
The [placement rule](#eviction-priority) permits eviction at any eligible
location when every conflicting owner has strictly lower priority.
A fixed requirement gives only one candidate, so no tie-break is needed.

When several registers permit eviction, prefer

1. The lowest maximum eviction priority among the conflicting slices.
2. The fewest distinct conflicting slices if the maxima are equal.
3. The earliest register in [probe order](#register-probe-order) if both
   measures tie.

Count each conflicting slice once, even when it occupies several
intervals. The [probe](#resumable-register-probes) and
[conflict marks](#tracking-conflicting-slices) let the assigner collect
these costs without changing any assignments.

### Choosing a split point

Both kinds of split return two unassigned children to the strategy. The
[cut rules](#linear-splits) determine which combinations of occurrence
index and transfer point are legal.

#### Constraint-driven splits

**Start with the longest prefix with compatible location requirements.**
The [requirement query](#constant-time-requirement-queries) returns the
index of the first occurrence that makes the intersection empty. Cut
immediately before that occurrence. Since each occurrence is individually
valid, this index lies inside the slice and
[admits a legal split](#constant-time-splittability). If the cut separates
occurrences of the same value, choose the latest legal transfer point,
`Early` of the first incompatible use. A cut before an independent
definition requires no transfer.

Compare this baseline with earlier loop entries using the same
[cut cost](#cost-of-a-split) and longest-prefix tie-break as the
conflict-free prefix search. Every shorter prefix remains compatible.
The right child may still require another constraint-driven split.

For example, in `Def(x0), Use(AnyRegister), Use(x1)`, the baseline keeps
the definition and the flexible use. Ignore other slices when choosing
both the cut and the transfer point. If a clobber occupies `x0` before
the transfer, leave that interference to pressure-driven splitting.

#### Pressure-driven splits

When a slice has compatible requirements but [the strategy chooses to
split](#choosing-a-step) because of interference, try the following options
in order. The first two searches reuse the registers probed for the
parent slice. Skip both if the parent has no candidate registers.
Stop at the first option that yields a legal cut.

1. **Conflict-free prefix.** Choose the register with the latest first
   conflict. [Find the longest prefix](#finding-the-longest-conflict-free-prefix)
   that fits this register with one binary search, including the coverage
   of any retained use.
2. **Earliest available register.** If no prefix fits, use the
   [resumable search](#finding-the-earliest-available-register) to find the
   earliest legal cut where a register is free at the right child's start.
3. **Bisect by occurrence count.** If neither search succeeds and the slice
   has at least two occurrences, use the middle interior index.
4. **Trim a single occurrence.** Cut at `Next(D)` for a definition or
   `Early(U)` for a use, following the
   [splittability test](#constant-time-splittability). If both ends can
   be trimmed, choose the cut that removes the most physical coverage
   from the slice retaining the use. Trim the left end first on a tie.
   A [Late use already at minimum coverage](#splitting-a-late-use-at-minimum-coverage)
   can still shed its outgoing continuation at Early.

#### Loop-aware cut selection

Use the [frequency intervals](#estimating-execution-frequency) to approximate
enclosing loop boundaries. On each side of the proposed cut, start at
the adjacent occurrence and [walk the frequency intervals](../src/jit/regalloc/split_strategy.cpp)
outward. At each new low, binary search the remaining occurrences for
the first one at or after the boundary. Only emit interior cuts before
definitions. Several boundaries in a gap can yield the same cut, so
exclude that index from the rest of the search. Adjacent loops with
the same frequency may be indistinguishable. This affects the candidates
considered by the strategy and leaves cut legality unchanged.

For both kinds of split, [compare the baseline](../src/jit/regalloc/split_strategy.cpp)
with legal alternatives at enclosing loop boundaries. Score the baseline
only when the first viable alternative appears. Singleton trims remain
unchanged. Minimize the
[estimated cost](#cost-of-a-split) among these candidates, then apply the
tie-break for that option.

| Option | Additional candidates | Tie-break |
|---|---|---|
| Compatible or conflict-free prefix | Earlier loop entries | Longest prefix |
| Earliest available register | Later loop exits with a register free at the right child's start | Earliest start |
| Bisection | Loop entries and exits | Smallest difference in child occurrence counts |

**Bisection and singleton trimming make pressure splitting complete.** Empty slices qualify
for the spill fallback. A nonempty slice reaching this search is
splittable. With two or more occurrences [any interior index works](#constant-time-splittability).
With one occurrence the same test supplies a legal trim.

#### Cost of a split

**Loop depth guides the choice of occurrence cut.** A packed slice can
span several blocks, but packing preserves each block parameter definition
and edge argument use. For a cut within one value, the
[cut bounds](#bounding-a-split-point-by-its-definition-and-use) keep every
legal transfer point in the same basic block. All those points have the
same estimated execution frequency under a block-level cost model.

Estimate the moves introduced by any cut assuming the children receive
different locations.

```text
cost(cut) = frequency of the new split transfer, if any
          + sum of frequencies of all connections crossing the cut
```

Use the containing block's frequency for a new split transfer. A cut
between live ranges contributes zero to this term.

For the second term, [`cut_cost`](../src/jit/regalloc/split_strategy.cpp)
chooses the child with fewer occurrences (either on a tie). Visit each
[connection](#connections) incident to its occurrences
in either direction. Add its frequency only if the other endpoint lies
in the other child's index range in the same bundle. Use the edge
frequency for `BlockEdge` and the instruction frequency for `SameAsInput`.
This counts each crossing once and excludes connections separated by
earlier splits. If one child is empty, the second term is zero.

**Within a live range.** Suppose all three ranges below share a slice.

```text
A(a):
    jump B(a)
B(b):
    use b
    use b
    branch condition, B(b), C(b)
C(c):
    return c
```

Cutting between the uses in B separates the parameter definition from
its backedge argument. If the left child gets `x0` and the right gets
`x1`, the split copies `x1 ← x0` and the backedge copies `x0 ← x1`.
At loop depth one, the estimated cost is `10 + 10 = 20`.

**Between live ranges.** Suppose four live ranges are packed in block
order A, B, C, D. Blocks B and C form a loop at depth one.
The [static frequency estimate](#estimating-execution-frequency)
gives B and C weight 10 and A and D weight 1.

```text
A(a):
    jump B(a)
B(b):
    branch condition, C(b), D(b)
C(c):
    jump B(c)
D(d):
    return d
```

| Cut | Crossing connections and frequencies | Estimated cost |
| --- | --- | ---: |
| Before the definition of `c` | B → C (10), C → B (10), B → D (1) | 21 |
| Before the definition of `b` | A → B (1) | 1 |

When pressure arises in C, cutting before B keeps the loop parameter and
backedge argument together and confines the potential move to the entry edge.

For a value carried unchanged around a loop, suppose the loop parameter
and backedge argument share a spill slot `S`. With the outer ranges in
separate slices, the entry and exit edges can use different registers.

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

## C++ representation and queries

C++ builds immutable tables once after packing.
Each allocation decision reads these tables and the current assignment.
Only the chosen [assignment step](#assignment-steps) changes the partition
or its locations.

The assigner borrows `PackedProblem` by const reference.
[`AllocationState`](../src/jit/regalloc/allocation_state.h) owns the spill
region, occupancy tables, conflict marks, scratch storage and
three indexed vectors. Typed IDs connect the state to the packed problem
without storing pointers into either object's vectors.

| Vector | Index | Contents |
|---|---|---|
| `slices` | `SliceId` | Immutable bundle ID, bounds, coverage, requirement summary, splittability, allocation priority and eviction priority |
| `slice_assignments` | `SliceId` | Optional `PhysicalLocation` |
| `bundle_partitions` | `BundleId` | A `BundlePartition` containing slice IDs in occurrence order |

[`initial_allocation_state`](../src/jit/regalloc/allocation_state.cpp)
creates one unassigned slice per bundle, including bundles with incompatible
requirements. It covers all occurrences and has no split points. Each
partition stores its first ID inline. `add_slice` appends a slice and an
empty assignment together. The caller updates the partition. IDs survive
vector growth, so callers can reacquire references after adding slices.

Placement and eviction change the assignment without changing the slice.
Splitting appends two new slices and replaces the parent ID in the partition.
Retired slices remain readable by ID. Only partition members are active.

On success, `assign()` moves the slice, location and partition vectors into
a read-only [`RegisterAllocationResult`](../src/jit/regalloc/assignment.h)
and records the final spill boundary. This preserves slice IDs without a
second pass. The production driver releases the working storage before
publication, which reads the result and the immutable packed problem.

### Constant-time slice creation

For a packed bundle with `n` occurrences, the interval list,
occurrence-to-interval index, cumulative gaps, benefit prefix sums and
[`nextChange` table](#constant-time-requirement-queries) take O(n) space.
Building them takes O(n + m log b) time for `m` misses in the
[frequency cache](#estimating-execution-frequency) and `b` frequency
entries. All descendants share these tables.

**Creating a slice takes O(1) time once the cut is known.** Its indices
and endpoints give a [clipped coverage view](#clipping-bundle-coverage).
The tables give the occupied length, benefit and requirement summary
without scanning occurrences. Together with the
[splittability test](#constant-time-splittability), these determine
[allocation priority](#slice-selection) and [eviction priority](#eviction-priority)
in constant time, including for empty slices.

This bound covers constructing the slice and its cached properties.
Choosing a cut, updating the partition and worklist, and probing locations
are separate operations.

### Clipping bundle coverage

During [finalization](#finalizing-bundles), append each range's cached
interval to the bundle's coverage vector. Keep touching intervals separate
so each definition starts a new interval. Store its zero-based index in
`interval_by_occurrence` for the definition and each of its uses. This costs
one `uint32_t` per occurrence.

For a nonempty slice `[i, j)`, look up the first and last intervals at
`i` and `j - 1`. This lets a register probe start directly at the first
interval. For an [empty slice](#empty-slices) `[k, k)`, use
`interval_by_occurrence[k]` for both ends. The occurrence at `k` is the
next use of the value carried between the two split points, even when
several empty slices precede that use.

For every slice of a valid partition of a well-formed bundle,

```text
coverage(slice) = coverage(bundle) ∩ [start(slice), end(slice))
```

The [split point bounds](#bounding-a-split-point-by-its-definition-and-use)
place each transfer inside the interval of the value it carries. Since
the slice selects consecutive occurrences, it includes every definition–use
group strictly between its first and last groups in full. Only the first
interval can lose a prefix and only the last can lose a suffix. A slice
within one group can shorten the same interval at both ends.

An empty slice carries one
[supplying definition](#split-transfers-preserve-the-supplying-definition)
between its endpoints, so the original interval covers the entire span.
Clipping preserves gaps and allows sibling slices to overlap. The assigner
can therefore reuse the bundle's coverage without rebuilding an interval
list for each child. The [physical endpoints](#physical-coverage) alone
do not give the occupied length when the bundle has gaps.

### Constant-time coverage length and register benefit

During [finalization](#finalizing-bundles), build two cumulative tables.

- `gaps[k]` counts the total unoccupied length between the first interval
  and the start of interval `k`. Store one entry per coverage interval.
  Start at zero. Each time we append an interval, add its start minus
  the previous interval's exclusive end. Touching intervals add zero.
- `prefixBenefit[k]` sums the [estimated frequencies](#estimating-execution-frequency)
  of occurrences satisfying `benefitsFromRegister` at indices strictly below
  `k`. Start at zero and include a final entry after the last occurrence.

Store `prefixBenefit` as exact, unscaled `uint64_t` sums. With a 32-bit
occurrence count and the depth-nine cap, the largest possible sum is
`(2^32 − 1) × 10^9 < 2^62`. Saturating a prefix would lose information
when subtracting two entries. Apply the [eviction weight scale](#eviction-weight-and-transfer-cost)
only after subtraction.

For a slice with occurrence indices `[i, j)`, take the inclusive interval
indices `first` and `last` and physical endpoints `[start, end)` from
[`SliceCoverage`](../src/jit/regalloc/coverage.h).

```text
coverageLength = (end − start) − (gaps[last] − gaps[first])
benefit        = prefixBenefit[j] − prefixBenefit[i]
```

By [clipping](#clipping-bundle-coverage), the endpoints can shorten the
first and last intervals but leave every gap between them intact. For
example, a bundle covering `[0, 10)`, `[15, 20)` and `[30, 40)` has
cumulative gap lengths 0, 5 and 15. Clipping to `[4, 34)` gives
`(34 − 4) − (15 − 0) = 15` occupied positions.

An empty slice lies within one interval, so `first = last` and the gap
terms cancel. Its length is `end − start` and its benefit is zero since
`i = j`.

### Constant-time requirement queries

In a backward pass, store one index `nextChange[i]` per occurrence. It names
the first later occurrence whose requirement changes `req[i]` under
intersection, or the bundle length `n` if none does. A change can tighten
the summary or make it `Incompatible`.

[Finalization](../src/jit/regalloc/requirements.cpp) fills the table
from right to left. Each jump reads an entry already computed.

```text
for i from n − 1 down to 0:
    j = i + 1
    while j < n and intersect(req[i], req[j]) == req[i]:
        j = nextChange[j]
    nextChange[i] = j
```

**Why a jump is safe.** When `req[j]` leaves `req[i]` unchanged, every
location accepted by `req[i]` satisfies `req[j]`. Each skipped requirement
accepts all locations satisfying `req[j]`, so it also leaves `req[i]`
unchanged.

**Query the slice by following the links directly.** Start at the first
occurrence. At each visited index `i`, the intersection so far is exactly
`req[i]`. The next change either conflicts with that requirement or
tightens it to exactly the requirement at the new index. This follows
from the three allowed forms. A compatible change from `AnyLocation`
accepts the new requirement, and `AnyRegister` can tighten only to a
fixed register in the allocatable pool. A fixed location cannot tighten
further. Repeated references to the same storage leave the first spelling
intact.

```text
summarize(beginIdx, endIdx):
    if beginIdx == endIdx:
        return AnyLocation
    i = beginIdx
    while nextChange[i] < endIdx:
        j = nextChange[i]
        if intersect(req[i], req[j]) == Incompatible:
            return Incompatible(j)
        i = j
    return req[i]
```

A link at or beyond the exclusive end finishes the query without reading
the destination. A conflict returns the absolute bundle index of the first
incompatible occurrence, which gives the [constraint-driven cut](#constraint-driven-splits).

**Bounds.** While building an entry, the requirements skipped by successive
jumps all accept `req[i]` and strictly tighten along the chain. At most
three jumps are possible, through `AnyLocation`, `AnyRegister` and a fixed
location. Construction takes linear time. A query takes at most two
successful tightenings and one failed intersection, independent of the
slice length.

### Locating a parent for splitting

The pending queue holds stable slice IDs. To locate a parent in its bundle's
partition, [`split`](../src/jit/regalloc/split.cpp) uses
`std::ranges::lower_bound` on `(beginIdx, incoming)`. This key strictly
increases between adjacent slices `A` and `B`.

- If `A` is nonempty, `A.beginIdx < A.endIdx = B.beginIdx`.
- If `A` is empty, the indices coincide and
  [adjacency and ordering](#adjacency-and-ordering) give
  `A.incoming < A.outgoing = B.incoming`.

Lookup takes O(log s) for `s` active slices. A retired parent shares its
key with its left child, so membership also requires an exact ID match.

Callers with arbitrary requests, including the differential runner, must
first use `can_split` to check the ID, membership, absence of an assignment
and cut legality. The strategy can call `split` directly once it has chosen
a legal cut for an active, unassigned slice. Debug assertions check these
preconditions using the same lookup needed for replacement.

### Looking up an occurrence during assignment

The C++ assignment keeps an ordered vector of slice IDs for each packed
bundle. Given a valid occurrence index `k` in that bundle, use
`std::ranges::upper_bound` on `endIdx` to find the **first slice with
`endIdx > k`**. Read its optional location directly.

The [partition invariant](#state-invariants) makes the end indices
nondecreasing. The first matching slice starts at zero or at the preceding
slice's end, so `beginIdx ≤ k < endIdx`. This skips empty slices even when
several share an end index. No separate occurrence-to-slice map is needed.

For a bundle with `s` slices, lookup takes O(log s). Placement and eviction
leave the vector unchanged. Replacing one ID with two on a split can shift
O(s) IDs, separate from [creating the children](#constant-time-slice-creation).

### Occupancy by physical location

The assignment maintains one sorted vector of occupied intervals per
physical register, fixed stack cell or physical spill slot. All access widths
of a register share its vector. After every step, the vector must contain
exactly the intervals of the slices assigned to that location, each
labelled by its owner.

Store the clipped `start` and exclusive `end` directly in each vector entry
alongside the owning slice ID. A slice contributes one entry per interval
of its [clipped coverage](#clipping-bundle-coverage), preserving gaps.
Splits can shorten the first and last intervals. Storing the resulting
endpoints lets probes compare positions without consulting the slice or
its immutable bundle.

Intervals in one vector are disjoint, so sorting by start also orders
their ends. To probe `[a, b)`, binary search for the first entry with
`end > a`. It overlaps exactly when it exists and `start < b`.
[Resumable probes](#resumable-register-probes) can continue from there.

`Split` leaves occupancy unchanged because the parent and both children
are unassigned. [Rank-3 slices](#eviction-priority) share the same vector.
Once placed, they cannot be evicted, but later splits can produce new
rank-3 slices anywhere in the position order.

### Resumable register probes

Probe each register in preference order. If the overlap iterator is
exhausted on the first call, the register is free. For the
[zero-benefit spillable case](#choosing-a-step), discard the iterator
after the availability test. Otherwise save the first conflict and the
iterator positioned immediately after it.

[Eviction analysis](#choosing-evictions) examines the saved conflict
and continues with a **copy** of the iterator. If eviction fails, the
[prefix search](#finding-the-longest-conflict-free-prefix) needs only
the first conflict on each register. The
[earliest availability search](#finding-the-earliest-available-register)
can then resume the original iterators.

This uses constant traversal state per register. The two searches can
visit some overlaps twice without storing a history. Occupancy stays
unchanged throughout the decision. Discard all iterators before applying
`Place` or `Split`.

### Tracking conflicting slices

**Use one generation per allocation decision.** During
[eviction analysis](#choosing-evictions), stamp each conflicting slice
when first encountered, including the saved first conflict. Update the
candidate's conflict count and maximum eviction priority only on that first
encounter. Each assigned slice occupies exactly one
physical location, so probes of distinct locations cannot mark the same
slice. Clear all stamps before reusing a generation on counter wraparound.

Finish enumerating conflicts for the winning location before committing
to eviction. Within its occupancy vector, the current stamp identifies
exactly the victims. Marks from rejected candidates belong to other
locations. The [filtered merge](#updating-occupancy-during-placement)
therefore needs no separate victim list.

### Updating occupancy during placement

The probe saves the first insertion index in `FreePlacement` before
advancing across any gaps. If that index is the end of the occupancy
vector, append all clipped intervals directly. The first interval follows
every occupant and the remaining intervals are already sorted. For an
interior insertion, insert a single interval directly or copy the unchanged
prefix into scratch storage and merge the remaining entries with the
slice's clipped intervals.

When evicting, `Place` combines eviction and insertion in one filtered merge.
Merge the location's occupancy vector and the selected slice's clipped
intervals in start order into a reusable scratch vector owned by the
assignment. Skip every entry whose owner carries the
[current generation](#tracking-conflicting-slices).
On the first such entry for each victim, clear its assigned location
and append its ID to the returned `EvictedSlices` vector. The first four
IDs fit inline. Leave the stamp intact so later intervals of the same
victim are skipped too, even outside the selected slice's coverage.
The cleared location prevents recording the victim twice.

The probe has identified every conflicting owner, so the surviving
intervals and the new intervals are disjoint. Swap the completed vector
into the location and clear the scratch vector, retaining its capacity.
For `n` existing entries and `k` new intervals, the merge takes O(n + k)
time. Worklist updates for requeued victims are separate.

### Finding the longest conflict-free prefix

Keep the start of the first overlap from each register probe. Among
registers satisfying the slice's requirements, let `P` be the latest
such start. A left child keeps the parent's physical start and
[clips the same bundle coverage](#clipping-bundle-coverage) at its end.
Any prefix ending by an earlier first conflict also fits on the register
chosen for `P`. Only that register needs a prefix search.

Binary search the nonempty slice's [minimum coverage ends](#physical-coverage)
once. Cut before the first occurrence whose minimum end exceeds `P`.
If every occurrence fits, cut at `endIdx`.

- Before an independent definition, cut without a transfer.
- For a transfer, choose the latest even point allowed by the
  [cut bounds](#linear-splits) at or before `P`. The search already
  accounts for the full minimum coverage of every retained use.
- A cut at `beginIdx` requires a transfer strictly after the incoming point.
  If that cut is needed but unavailable, no prefix fits.

**The trailing cut always exists when every occurrence fits.** The slice
covers `P` even though its last occurrence ends at or before `P`. Only an
outgoing point `Q > P` can extend coverage that far. The last occurrence's
lower cut bound is even and at most `P`, so the latest even position at or
before `P` satisfies that bound and lies strictly before `Q`.

### Finding the earliest available register

Use one monotonic occurrence cursor shared by all candidate registers.
It finds the earliest legal cut whose right child starts at or after a
given position. Each register has its own resumable overlap iterator over
the intersections of its occupied intervals with the slice's
[clipped coverage](#clipping-bundle-coverage), in position order.

```text
cut = first legal cut
while cut exists:
    P = rightStart(cut)
    for each candidate register:
        skip overlaps ending at or before P
        if exhausted or current overlap starts after P:
            return cut
    T = minimum end of the current overlaps
    advance cut to the first legal right start at or after T
return none
```

Every legal right start lies in the parent's coverage. If every register
has an overlap covering `P`, all are occupied throughout `[P, T)`. The
shared cursor can skip that entire interval. At the new start, advance
only iterators whose current overlap has ended. Another occupant may
start exactly where the previous one ended.

Start each register at its [saved first conflict](#resumable-register-probes).
When that conflict ends, advance using the original iterator.

For an interior cut before occurrence `k`, the latest possible right
start is `minimumStart(k)`. These bounds are nondecreasing. Walk forward
for nearby cuts. For a large jump to position `p`, binary search the
remaining interior indices for the first bound at least `p`.

- Before a use, choose the first even point at or after both `p` and the
  [lower cut bound](#linear-splits). The upper bound is `Early` of the use.
- Before an independent definition, use its physical start directly,
  even if it is Late. This cut introduces no transfer.

Check the two outer indices separately in order using the strict endpoint
bounds. After a jump, keep the current index if it still admits a later
transfer point. For example, with legal points 8, 10, 12 and 14 at one
index, a conflict ending at 11 advances the cursor to 12 at that same index.

## Recovering transfers from the final partition

Reconstructing a split transfer requires two facts about the partition.
Each destination has one source, and both ends carry the same scanned
definition. These facts depend only on the immutable bundles and the
structural clauses of [`Valid`](#state-invariants). They also hold for
partial assignments, where the [clipping argument](#clipping-bundle-coverage)
uses them before the locations are known.

### Finding the source slice

Fix an active point `P` in one bundle. Every outgoing `P` is immediately
followed by an incoming `P`. The first slice receiving at `P` has a
predecessor. It cannot share an incoming point with that predecessor, so
adjacency requires the predecessor to supply `P`.

**Between two incoming references to `P`, every element has position `P`.**
The earlier destination cannot be empty, since an empty slice must end at a
later point. It therefore starts with a use `U` at `Early(U) = P`. By
[bundle well-formedness](#well-formed-bundles), any later definition `D` has
`Next(D) > P`. Thus no definition can intervene.

**All destinations at `P` are consecutive.** Without an intervening
definition, every intervening slice must have an incoming point by the
[endpoint checks](#slice-endpoint-checks). Ordering forces it to be `P`.

The [cache equation](#adjacency-and-ordering) gives an outgoing `P` only
to the predecessor of the first destination in this run. This lets the
[publication scan](#reconstructing-split-transfers-in-one-pass) read one
source for the entire run.

### The definition supplying a use

For a bundle `b` and an occurrence boundary `k`, let `origin(b, k)` be
the anchor and position of the last definition strictly before `k`, or
`none` if there is no such definition. The anchor identifies the value.
The position bounds when it becomes available. In
[Lean](../proofs/jit/CloverJIT/Allocation/ValueFlow.lean),
`supplyingDefinition` folds over the first `k` occurrences of the immutable
bundle. No definition index or live range identity is stored.

Packing preserves each definition and its uses as a group. Thus a use at
index `k` has a defined origin. Advancing past a use leaves the origin
unchanged. Advancing past a definition records its anchor and position.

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
slice. Its incoming point requires a leading use `U` by the
[endpoint checks](#slice-endpoint-checks).

Since `U` is a use, `origin(b, k)` names its definition `D`. In the
ordered sequence, `D` precedes the first incoming `P` and `U` follows it.
Hence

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

## Publishing the result

[C++ publication](../src/jit/regalloc/publication.cpp) returns
`RegisterAllocation` directly. In one traversal of the active slices in
partition order, `publish_slices` fills the [occurrence map](#occurrence-assignments)
and [reference maps](jit-reference-maps.md#root-selection-during-publication)
and returns a `RegisterTransferPlan`. The plan groups
[split transfers](#reconstructing-split-transfers-in-one-pass) by numerical
position and edge transfers by edge ID. The differential runner compares
these groups with Lean without constructing a graph.

In the JIT, `publish` [attaches](#transfer-placement) these transfers to
the original graph by ID and stores the frame layout. The materializer
consumes the resulting schedule.

For each `EdgeArgument`, visit its [incident entries](#finalizing-bundles).
The current slice supplies the source location. Look up the
[owning slice](#looking-up-an-occurrence-during-assignment) of the parameter
at the other end to get the destination. This works even if the parameter
has yet to be visited. Skipping reverse entries at results and all
`SameAsInput` entries processes each edge binding exactly once.

Lean reads the supplied connections directly and projects logical spill
slots through the [frame layout](#spill-slot-frame-layout). C++ already
has physical locations in `slice_assignments`.

[`Publication.AgreesWithScan`](../proofs/jit/CloverJIT/Allocation/Correctness.lean)
relates these outputs to the scan. Each occurrence has exactly one legal
location, each parallel phase has unique destinations, and uses and edge
bindings receive the values of their supplying definitions. These properties
alone cannot rule out two simultaneous, unused definitions sharing a register.
The published tables omit slice coverage. The `allocation_correct` theorem
proves physical non-interference separately on the projected assignment
that produced those tables.

### Occurrence assignments

[`OccurrenceAssignments`](../src/jit/regalloc/publication.h) aliases a single
map from `OccurrenceAnchor` to `PhysicalLocation`. The bundle supplies the
allocation type when deriving transfers. Visit the active slices in any order
and record each slice's location under every anchor it owns. Unique anchors and
[unique ownership](#the-distinct-occurrence-invariant) give exactly one
entry per scanned occurrence, including operands, results, temporaries,
clobbers, recovery uses, edge arguments and parameters.

After materialization, [`RegisterAllocatedCFG`](../src/jit/emission_assignments.h)
holds the session-owned graph pointer and `EffectiveAssignments`. The latter
owns the occurrence map, frame layout and instruction ID overlay. Its
`input`, `result` and `temporary` queries project the requested occurrence to
a register or an FP-relative byte offset. Each operand has its own entry.
The emitter can compare the entries for a
[destructive input and result](#destructive-inputs) directly.

The materializer can rebuild a conditional branch with a new instruction
ID while preserving its condition operand. Keep
[`InstructionIdOverlay`](../src/jit/cfg_materializer.h) so the
emitter can recover the original ID
before constructing the operand or temporary anchor. The index stays the
same. Unchanged instructions retain their IDs.

### A forwarded definition across two splits

The `ForwardedDefinitionAcrossTwoSplits`
[regression test](../tests/test_jit_allocation_integration.cpp) illustrates why
the schedule and the occurrence lookup need a joint theorem.

```text
a = parameter      x0
                   x1 ← x0
b = guard a        x1
                   x0 ← x1
return b           x0
```

With [scanner aliases](#forwarding-guards), the guard
[looks up](../src/jit/emission_assignments.h) its input operand anchor and
gets `x1`. The return looks up its own operand anchor and gets `x0`.
Neither lookup requires a result occurrence or a map entry for `b`.

### Parallel transfer schedule

Derive transfers from two sources.

- At a split point, copy from the source slice to every destination slice
  using the [ordered scan](#reconstructing-split-transfers-in-one-pass).
- For each supplied `BlockEdge` pair, add
  `location(parameter) ← location(argument)` to the set for that edge.
  Repeated arguments contribute separate pairs.

Split endpoints share a bundle. Edge endpoints may belong to different
bundles, but [connection validity](#well-formed-allocation-problems)
guarantees identical allocation types. Either endpoint determines the
copy width and register class, including for stack-to-stack transfers.

After resolving physical locations, eliminate identity transfers and omit
empty sets. [Transfer placement](#transfer-placement) attaches the remaining
sets to graph identities using the scanner's numbering traversal.

### Reconstructing split transfers in one pass

[Publication](../src/jit/regalloc/publication.cpp) records occurrence
locations and reconstructs split transfers in the same traversal. Visit each
bundle separately, scanning its active slices in order. Inspect both optional
references even when the slice owns no occurrences.

1. For an incoming point, add a transfer from its recorded source to this
   slice's assigned location. Keep the source for later destinations.
2. For an outgoing point, record this slice's assigned location as the
   source for that point.

The [destinations of a point are consecutive](#finding-the-source-slice),
so the scan needs only the most recent source in each bundle. Process the
incoming reference first. An empty slice can receive at one point and
immediately become the recorded source for the next.

### Repeated call arguments

Pack the definition of `a` and the three arguments of `call(a, a, a)` at indices
0 through 3. Cut at indices 1, 2 and 3, all at point `P`. The first cut
establishes A as the source. Each subsequent cut shares the incoming
reference. No occurrence moves or changes index.

| Slice | Indices | Occurrence | Incoming | Outgoing |
|---|---|---|---|---|
| A | `[0, 1)` | Define `a` | — | `P` |
| B | `[1, 2)` | Operand 0 | `P` | — |
| C | `[2, 3)` | Operand 1 | `P` | — |
| D | `[3, 4)` | Operand 2 | `P` | — |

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
across the call. Both destinations read the same incoming location.

```text
before call    { stack[0] ← x2, x1 ← x2 }
```

### Reference maps

[Publication](../src/jit/regalloc/publication.cpp) records a writable
root when one interval of a `GPR64Tagged` slice covers both Early and
Late at a [recorded stop](jit-reference-maps.md#site-recording-during-live-range-scanning).
A slice with no occurrences can still carry a live value between a store
and a reload. Two adjacent intervals for different values in one
register cannot satisfy the test together. The caller code cell in the
frame header is a separate structural root.

Each incoming edge establishes the same parameter locations and allocation
types. One map therefore describes the stop regardless of the incoming
edge. [Materialization](jit-reference-maps.md#machine-graph-ownership)
projects the selected locations to registers and FP-relative offsets.

## From assigned locations to physical storage

The publication proof first fixes storage identities, then uses
non-interference to show that each parallel set has unique destinations.
This makes the set a valid input to the parallel transfer semantics.

### Managed JIT frame

**The AArch64 pipeline keeps the compatible frame header and
starts spill allocation at byte offset zero.** The boundary is exclusive.
The first eight-byte spill occupies `[FP - 8, FP)`. The
[frame layout](jit-reference-maps.md#resolving-stack-locations) reserves
the outgoing argument area below the spills and rounds each area to
16 bytes. Both areas can be empty.

| Byte offset from FP | Contents |
|---|---|
| +24 | Interpreter return PC |
| +16 | Return code object |
| +8 | Compiled return PC, used to save the link register |
| 0 | Previous FP |
| −8, −16, … | Allocator-created eight-byte spills, as needed |
| Below the aligned spill area | Reserved outgoing arguments, starting at the call-time SP |

The [entry constraints](../src/jit/aarch64_allocation_constraints.cpp)
fix the [header fields](../src/bytecode/code_object.h) in memory and the
supported arguments and accumulator in registers. The current entry thunks
can load arguments from the caller-provided frame. Compiled execution
requires no additional argument homes, interpreter locals, temporaries or
continuation slots below FP. Keep fixed-location support for the header
and ABI constraints. `BytecodeStateOrder` describes recovery destinations
and does not determine spill offsets.

Tagged values, raw words and unboxed floats can all spill. Ordinary
clobbers, occurrence requirements and splits handle live-through values
at supported calls. A feasible scan must complete allocation.

#### Reusing the frame on a side exit

A JIT spill and an interpreter destination may occupy the same bytes.
The [transition emitter](../src/jit/transition_program_emitter.cpp) boxes
captured floats into transition scratch as needed, then orders the
interpreter writes as a parallel assignment. For example, if two spills
at FP − 8 and FP − 16 must exchange places, preserve one source in
transition scratch before overwriting either source. The
[executor](../src/jit/transition_executor.cpp) clears interpreter padding
and continuation slots after the transfers. No dedicated move scratch
slot is needed in the managed frame.

In-place recovery needs enough space below FP for the larger of the
compiled frame and the interpreter recovery frame, including padding.
The [JIT code object](../src/jit/jit_code_object.h) retains the compiled
`FrameLayout`. Entry assumes sufficient managed stack space.

#### Frame visibility at safepoints

Whenever the [root visitor](../src/memory/managed_frame_roots.h) can inspect
a frame, its interpreter root slots must contain valid tagged values.
Compiled entry skips the interpreter's `Enter` poll. Requests remain
pending through compiled execution and the transition executor.

On normal return, the compiled callee has left the frame chain before the
interpreter can service the request. On a side exit, the executor restores
the captured values and clears padding and continuation slots before
resuming the interpreter. In both cases raw spills are invisible to the
interpreter root visitor.

A [continuing compiled poll](jit-reference-maps.md#first-executable-poll)
requires a walker that uses the compiled frame's reference map to select
writable cells. Python calls from compiled code and return adapters remain
separate work.

### Spill-slot frame layout

Lean keeps logical slots until publication. C++ accepts an initial
boundary so that tests and other targets can reserve fixed storage.
The [managed JIT frame](#managed-jit-frame) uses zero. The allocator's
[`SpillRegion`](../src/jit/regalloc/spill_region.h) stores the current
boundary and a vector of signed byte offsets per access width. For each
fresh slot, subtract the reservation size (at least eight bytes), align
down to a multiple of that size and append the offset to its vector.

`count(type)` and `slot(type, index)` enumerate candidates in creation
order. The index is stable within the size class. Each lookup constructs a
`PhysicalLocation` with stack kind `SpillSlot` on demand. Reusing a slot
leaves the boundary unchanged. The caller computes the spill extent,
including padding, as `int64_t(initial_boundary) - final_boundary`.
With the JIT's zero initial boundary, `RegisterAllocationResult::managed_frame_spill_extent()`
divides `-int64_t(final_boundary)` by `sizeof(Value)` to report runtime slots.
Even at `INT32_MIN`, the extent fits in a `uint32_t` (2²⁸ eight-byte slots).

The compiler checks incoming parameter and spill offsets before narrowing
them to signed 32-bit displacements. An unrepresentable offset is a fatal
compiler invariant violation.

To compare C++ with Lean, associate each logical slot with its concrete
extent at creation. Each new mapping must preserve all previous mappings
and satisfy the same alignment and interference laws. The differential
fixtures can use a different offset convention provided the comparison
accounts for that mapping.

Map each used slot ID to one aligned byte extent of its size class.
Distinct IDs receive disjoint extents outside the fixed frame regions.
All slices assigned the same ID use the same offset. Legal placement
ensures that their access widths equal the slot size. The target identifies
stack accesses with equal areas, offsets and widths as the same storage, so
[`sameSlot`](../proofs/jit/CloverJIT/Allocation/FrameLayout.lean) follows
even across register classes. **Every spill and reload accesses the whole
cell.** Frame layout may reserve additional space for alignment or offset
encoding.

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

A slot's contents are unconstrained between occupied intervals. If a
value returns to that slot after a register slice, derive the store as
usual. At a single boundary, multiple reloads can read the same incoming
slot without extending its coverage.

Slices with disjoint coverage can reuse a whole slot. For example, at a
shared boundary a reload can read a `SIMD64` value before a store replaces
it with a `GPR64Raw` value in the same parallel phase.

### Projecting stack locations

The allocator and occurrence map retain the
[stack location kind](../src/jit/physical_location.h) for emission,
diagnostics and printing. In the active JIT frame, fixed header fields and
spill slots occupy disjoint regions. Stack kinds alone cannot establish
disjointness when [restoring an interpreter frame](#reusing-the-frame-on-a-side-exit).

To project a stack access to its [physical byte extent](../src/jit/transfer_storage.h),
use the signed 32-bit [byte offset](../src/jit/physical_location.h) directly.
The allocation type determines the access width. AArch64 currently uses
eight-byte values. For a four-byte spill, the generic C++ layout reserves
eight bytes of frame space and accesses the first four. The other four bytes are padding.
The offset must fit the frame representation. Storage identity uses the
area, offset and width. The logical slot ID drops out after projection.

**Every stack location, including a fixed location, denotes a whole cell.
Distinct cells have disjoint physical extents.** A slice can occupy a
physical stack cell only if one of its occurrences requires that storage.
Packing preserves the typed occurrences, so [publication](../proofs/jit/CloverJIT/Allocation/StorageCompatibility.lean)
can trace that requirement back to the scan and apply `LiveRangeScan.FixedAlias`.
An empty slice has no such occurrence and must use a logical spill slot
if assigned to memory. Frame layout keeps spills clear of all reserved
JIT storage, including cells absent from the scan. Interpreter destinations
belong to the [reconstructed layout](#reusing-the-frame-on-a-side-exit).

For example, GPR64Raw and SIMD64 accesses can share the cell `[0, 8)` at
different times. A SIMD128 access to `[0, 16)` would require a different
cell overlapping the first. The layout excludes this combination even when
the accesses occur in separate sequences.

This strengthens the
[current frame layout contract](jit-register-allocation-materialization.md#shared-frame-layout).
For example, an incoming parameter and an outgoing argument at the same
byte offset would violate the disjointness requirement for distinct regions.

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

For each value-carrying interval `I = [a, b)`, let `D(I)` be its supplying
definition. If `I` starts at a definition, use that definition. If it starts
at an incoming transfer, use the [origin](#the-definition-supplying-a-use)
at the slice's `beginIdx`. [Split transfers](#split-transfers-preserve-the-supplying-definition)
preserve this origin even through empty slices.

[Physical coverage](#physical-coverage) reserves storage. The
[initializing event](#derived-properties-of-a-slice) determines when the
value becomes available. An incoming transfer at Early precedes all Early
and Late reads of that instruction. A definition in the instruction cannot
supply any of those reads. Temporaries and clobbers reserve
storage without supplying values to later uses.

### Transfer preservation over an arbitrary value domain

Let `V` be any value domain. For an interval `I`, write `type(I)` for
its allocation type and `storage(I)` for its assigned physical storage.
[Agreement](../proofs/jit/CloverJIT/Allocation/RunSuppliers.lean) compares
the contents of that storage with the result expected for the allocation
type and supplying definition whenever the value is available.

```text
agrees(I) := physical[storage(I)] = expected(type(I), D(I))
```

At a block-local transfer boundary `P`, require agreement on each side of
the parallel transfers according to when the value is available.

```text
Immediately before the parallel transfers
    a < P ≤ b                              → agrees(I)

Immediately after the parallel transfers
    a ≤ P < b  and  (a < P or I starts with an incoming transfer)
                                           → agrees(I)
```

The before condition includes a source ending exactly at `P`. The after
condition covers two cases.

- **Continuing interval** (`a < P < b`). Agreement already held before the
  transfer. Every destination occupies its location at `P`, so
  non-interference protects the continuing value from all writes.
- **Receiving interval** (`a = P`). The source reaches `P` from the left.
  The transfer reads the source before any writes. If the source ends
  at `P` and the locations coincide, agreement holds without a move.

An Early definition starting at `P` already reserves its location, but the
instruction has yet to produce its value. The after condition therefore
makes no claim about its contents.

The materializer's
[`executePhase`](../proofs/jit/CloverJIT/TransferEffect.lean) copies from
the incoming state for any `V`. For a split transfer from the source's
final interval `A` to a destination's first interval `B`, we have

```text
physical_after[storage(B)] = physical_before[storage(A)]
                           = expected(type(A), D(A))
                           = expected(type(B), D(B))
```

The first equality follows from parallel reads and
[unique destinations](#destination-uniqueness), including omitted identities.
The second uses agreement immediately before the transfer. The third uses
`type(A) = type(B)` within a bundle and `D(A) = D(B)`. The same argument covers
the following choices of `expected`.

| Domain `V` | What a definition supplies | What agreement establishes |
|---|---|---|
| Values | The value produced by this execution of the definition | Each read receives the intended value |
| `Option OccurrenceAnchor` | `some` of the definition anchor | Each use observes its supplying definition |
| `Option AllocationType` | `some` of the defining bundle's allocation type | Each read receives its declared type |

The [same induction over positions](../proofs/jit/CloverJIT/Allocation/Provenance.lean)
tracks either definition anchors or allocation types. Both start with
`none` in every cell at position zero. Each step executes the published
split transfers and then applies the definition writes. Dead storage may
retain its last type because agreement constrains only available values.

Use the typing reached at the start of each uninterrupted sequence.
Before each phase, source agreement establishes
[`PhaseReads`](../proofs/jit/CloverJIT/Refinement.lean). Transfer
preservation gives agreement for the next phase. Induction over the phases
yields `TraceReads`, so the initial typing witnesses `TypeConsistent` for
the whole sequence.

### Agreement across occurrences

Consider one execution of an instruction under the scanned timing model.
Start with agreement immediately after the incoming transfers. Follow the
[timings supplied by the scan](#immutable-allocation-input).

- **Use.** The occurrence map gives `storage(I)`. Agreement gives the
  value of the use's scanned definition. Non-interference protects that
  value through the read, including a Late recovery read after an Early
  use of the same value.
- **Definition.** Writing `expected(type(I), D(I))` to the assigned location
  establishes agreement for the new interval `I`. A Late definition may reuse
  an Early input's location once its coverage ends. Temporaries and clobbers
  reserve their locations even though no use observes their results.

Every value needed at the next transfer boundary either retained agreement
or acquired it at a definition. For a path ending in a side exit, apply the
use case to each recovery occurrence. The argument requires no
interpretation of the operation or its branch condition.

### Establishing the successor's entry invariant

For each supplied `BlockEdge edge argument parameter`, let `A` contain the
argument use and `B` start at the parameter definition. The occurrence map
supplies their locations regardless of packing or splitting. Let `before`
denote the physical state after the common exit transfers and `after` the
state after the selected edge.

```text
after[storage(B)] = before[storage(A)]
                  = expected_predecessor(type(A), D(A))
                  = expected_successor(type(B), D(B))
```

[Unique destinations](#destination-uniqueness) and parallel reads give the
first equality, even for repeated arguments and omitted identities. Each
argument is an Early use at exit, so agreement gives the second. The last
equality for values is the [`EdgeValuesAgree`](../proofs/jit/CloverJIT/Allocation/EdgeValues.lean)
premise. The successor parameter takes the predecessor argument's value.
On a backedge, the same definition can have different values in successive
executions.
For type agreement, [valid connections](#well-formed-allocation-problems)
ensure that both definitions have the same allocation type.

For example, consider a loop that swaps its parameters on each backedge.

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

The scanner establishes
[`EntryComplete`](../proofs/jit/CloverJIT/Allocation/EntryOrigins.lean)
for each incoming edge. Every scanned live range covering the successor's
entry position `Q` must start there with a parameter definition supplied by
that edge. The predicate takes the exit and entry positions explicitly,
so it also applies to edges with no parameters.

This property carries through packing and splitting. A use of a definition
from before `Q` must finish by `Q`, or its scanned live range would cross
entry. An outgoing transfer can extend the run only as far as the next
use, even across empty slices. Thus every run covering `Q` starts with a
supplied parameter definition. These are exactly the runs available
before the first instruction's transfers at `Q + 1`.

Agreement for each supplied parameter then establishes agreement at the
successor's entry. Induction from function entry covers any number of
loop iterations.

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

The [placement proof](../proofs/jit/CloverJIT/Allocation/SplitPlacement.lean)
assumes each scanned range fits within one block’s interval `[start, stop)`.
The definition and last use determine the range’s bounds. For a terminal
block, `stop` is the exit position. For a branch, `stop` is one position
later so an Early edge argument can occupy the exit. In both cases the
next block starts two positions after the exit. Every split lies at an
even position strictly between `start` and `stop`. Its full parallel
phase comes first at the corresponding schedule position.

The [edge placement proof](../proofs/jit/CloverJIT/Allocation/EdgePlacement.lean)
requires a unique edge ID for each outgoing arm across the graph. Two
arms may target the same block. The scanner must associate each supplied
binding with an existing arm and its numbered exit. Several bindings can
share that arm, as when `jump B(a, a)` passes one value to two parameters.
Every published edge phase then follows the common exit sequence on
exactly one arm. The scanner remains responsible for supplying every
required binding and matching it to the correct successor parameter.

Publication groups split transfers by position in an `absl::btree_map`.
[Graph attachment](../src/jit/register_transfer_schedule.cpp) repeats the scanner’s
[numbering traversal](#position-numbering) on the unchanged graph. A single
iterator advances through the populated positions below each block’s exclusive
stop. At a branch exit the phase belongs to the block ID. Otherwise
[`BlockPositions::instruction_index`](../src/jit/regalloc/numbering.h) maps
the Early position directly to the instruction’s index within the block.
This visits each block and each populated split point once. Edge phases
move into the schedule under their existing `BlockEdgeId`. The materializer
queries the schedule using the original graph's IDs before rebuilding blocks
and edges. It needs no knowledge of numerical positions.

A block parameter is a Late definition. The earliest legal split after it is
`Next`, the Early boundary of the block's first instruction. By then, each
parameter already holds its value in its assigned location, either through
the [fixed ABI requirement](#instruction-fidelity) at function entry or
through a transfer on the selected incoming edge.

**No separate entry transfer point is needed.** Publication leaves
`AllocatedBlock.entry` empty and attaches the first split transfers to the
instruction they precede. If the body is empty, the terminator is that first
instruction.

| Transfer boundary | C++ schedule query | Lean attachment |
|---|---|---|
| Block entry | `entry(block)` returns an empty sequence | `entry` |
| Early of a body instruction | `before(id)` | `instruction.before` |
| Early of the terminator | `before(id)` | `beforeTerminator` |
| Block exit after a branch | `exit(block)` | `exit` |
| Individual successor edge | `edge(edge)` | `edge.moves` |

The [published schedule](../src/jit/register_transfer_schedule.h)
stores one `ParallelTransfer` (a vector of typed copies) per populated point. Each
[fixed use](#fixed-locations) gets its required location through its
slice, so it needs no separate copy phase. Schedule queries return an
empty sequence or a single reference to the stored vector. The
[`entry()` query](../src/jit/transfer_schedule.h) always returns an empty
sequence because splits after block parameters attach to the first instruction.
Keep the vectors stable and the original graph alive throughout
[materialization](../src/jit/cfg_materializer.h). Exit and edge remain
distinct queries, so their composition can still contain two phases.

Publication must place exactly the transfers derived for each boundary at
its [attachment](../proofs/jit/CloverJIT/Block.lean). The materializer's
[`schedule_coverage` theorem](../proofs/jit/CloverJIT/BlockProofs.lean) then
gives their execution order, including exit before the selected edge.

### Splitting after the terminator

The [scanner](../src/jit/regalloc/live_range_scanner.cpp) places edge argument uses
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

### Schedule validity

To apply [`materialize_sound`](../proofs/jit/CloverJIT/BlockProofs.lean),
the target proves reflexive interference and
[`ScratchSafe`](../proofs/jit/CloverJIT/Transfer.lean). Its scratch
disjointness obligations quantify over every `ProgramStorage` value.
The [target's representation](#register-eligibility) makes this exclusion
hold even for live-through values absent from the transfer schedule.
The materializer can thus protect locations absent from the schedule
without enumerating all program locations.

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

A phase may reload a SIMD64 value and store a GPR64Raw value into the same
eight-byte cell. A subsequent read of that cell must then use GPR64Raw until
another write changes its type. The
[test verifier](../tests/jit_transfer_verifier.cpp) checks reads and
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

[`allocation_materialize_sound`](../proofs/jit/CloverJIT/Allocation/Materialization.lean)
establishes refinement for each block produced by placing the published
schedule on the supplied block shapes. It assumes the numbered exits match
the scan. The [placement lemmas](#transfer-placement) separately require
range containment, existing arms and unique edge IDs to show that the
supplied shapes cover the transfers.

Correct packing and a complete valid assignment preserve scanned
value flow through materialization. Assume a well-formed scan, faithful
boundary placement, complete edge connections, a valid frame layout and the
materializer's target assumptions. Compare the same path and the same
sequence of definition values before and after allocation, starting with
agreement at function entry.

1. Packing preserves each definition and its uses. Each
   [split transfer](#split-transfers-preserve-the-supplying-definition)
   preserves the supplying definition. This identifies the value required
   in each [physical interval](#value-flow-in-assigned-locations).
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

### Agreement at intermediate transfer boundaries

The allocator proves agreement at every occurrence under the parallel
schedule semantics. The materializer preserves the final values and types
of each uninterrupted sequence. An intermediate state between phases need
never occur in the emitted code.

Suppose a conditional branch passes `(a, b)` to both successors. Before
the exit transfers, `x0` holds `a` and `x1` holds `b`, both of type
`GPR64Raw`. The true successor expects this arrangement. The false successor
expects `a` in `x1` and `b` in `x0`. The allocator assigns the edge arguments
on both arms to match the false successor.

```text
Block exit     { x0 ← x1, x1 ← x0 }
True edge      { x0 ← x1, x1 ← x0 }
False edge     {}
```

The materializer composes the common exit transfers with each arm separately.

| Arm | Combined effect | Successor receives |
|---|---|---|
| True | The two swaps cancel | `a` in `x0`, `b` in `x1` |
| False | The exit swap remains | `a` in `x1`, `b` in `x0` |

On the true arm, the scheduled edge transfer reads `b` from `x0` after the
exit swap. The allocator must justify that read and
[its type](#type-consistency-across-block-exit-and-edge-transfers).
No original instruction observes the intermediate state, so the emitted
true arm needs no copies.

### Future optimization

Eliminating redundant stores is an independent optimization. It would
require changing the value-flow proof. If a store is omitted, the receiving
slice can no longer rely on a transfer to establish agreement. Prove that
the slot already holds the required value and allocation type on every path
reaching that point. Reusing the same slot after a gap gives no such
guarantee.

## Verification and limitations

### What Lean establishes

The [axiom audit](../proofs/jit/CloverJIT/Audit.lean) checks the proof
dependencies. The main results build on one another.

| Result | Scope |
|---|---|
| [Packing](../proofs/jit/CloverJIT/Allocation/PackingProofs.lean) | Each scanned definition and its uses survive packing together with their allocation type. |
| [Termination](../proofs/jit/CloverJIT/Allocation/Termination.lean) | Every permitted step decreases the measure, including when the scan is infeasible. |
| [Completion](../proofs/jit/CloverJIT/Allocation/Completion.lean) | On well-formed, feasible input the loop completes and its recorded actions replay to the same final assignment. |
| [`allocation_correct`](../proofs/jit/CloverJIT/Allocation/Correctness.lean) | Given the frame layout laws, projected occupants do not interfere and the published result agrees with the scan. |
| [Block refinement](../proofs/jit/CloverJIT/Allocation/Materialization.lean) | Lowering the placed parallel phases preserves program storage and control-flow routing under the [materializer contract](#materializer-contract). |

The scan determines which uses, definitions and edges the proof covers.
A missing edge binding or clobber is a scanner or backend error. The
proof assumes target and layout laws and does not verify the C++ scanner,
allocator implementation, emitter or runtime transitions.

### C++ correspondence

The [differential harness](../tests/allocation_differential/compare.py)
runs the same problem, merge order and requested actions in Lean and C++.
It compares acceptance for each action, the final partitions, typed
occurrence locations and parallel transfer sets. A rejected action leaves
the state unchanged. Logical spill slots are matched to physical extents.

[Scanner fixtures](../tests/allocation_differential/test_scanner.py)
exercise this path with real MachineSSA graphs. The test runner replays
Lean reference actions through the C++ mechanisms. The production strategy
can choose different legal steps. It needs no trace collection.

| Risk | Regression coverage |
|---|---|
| Incorrect clipping, requirement summaries or priority | [Slice state](../tests/test_jit_allocation_state.cpp), [requirements](../tests/test_jit_allocation_requirements.cpp) and [priorities](../tests/test_jit_allocation_priority.cpp) |
| Missing conflicts or stale occupancy after eviction | [Overlap queries](../tests/test_jit_allocation_overlap.cpp) and [placement](../tests/test_jit_allocation_place.cpp) |
| Strategy fails to finish a feasible problem | [Generated problems and final-state checks](../tests/test_jit_allocation_assignment.cpp) |
| Repeated receivers lose their common source | [Both binary cut orders](../tests/allocation_differential/test_splits.py) and [publication](../tests/test_jit_allocation_publication.cpp) |
| Incorrect operand timing or edge binding | [Constraint validation](../tests/test_jit_allocation_constraints.cpp) and [scanning](../tests/test_jit_allocation_scanner.cpp) |
| Exit transfers overwrite a condition before the branch | [AArch64 execution on both arms](../tests/test_aarch64_execution.cpp) |

See the [Lean build and test instructions](../proofs/jit/README.md) and
[materializer differential tests](jit-register-allocation-materialization.md#differential-tests-for-the-materializer).

### Verification record

These results cover the AArch64 production switch at revision
`abb2993a8a4721afc739afc7a93f9e69d795351e`, before the subsequent
validator fix, regression tests and rebase.

| Check | Result |
|---|---|
| Debug, tiering off, `ninja -C build-debug all check` | 2,951 passed |
| Release, tiering on, `ninja -C build-release all check` | 2,927 passed, one skipped |
| Release including heavy tests, `ninja -C build-release check-all` | 3,013 passed, same skip |
| Lean, `lake build` and `lake build CloverJIT.Audit` in `proofs/jit` | 329 guarded axiom checks passed |
| Lean allocator and materializer format and runner suites, materializer CLI suite | All five passed |
| [Allocator differential suite](../tests/allocation_differential/) | 46 passed, including reference replay for 15 scanner fixtures |
| [Materializer differential suite](../tests/materializer_differential/) | 32 passed, plus 100 campaign comparisons at seed 4200 |

Release skips `SlabAllocatorDeathTest.RejectsInvalidStableSweepBitmap`
because it tests a Debug assertion. The Release counts overlap. Both
[generated register problems](../tests/test_jit_allocation_assignment.cpp)
and [allocation histories](../tests/jit_allocation_histories.cpp) use seeds
0 through 63.

For [Mandelbrot](../benchmark/mandelbrot.py), the test warmed up with
101 calls to `run(1)` before calling `run(100)`. Both Release configurations
and CPython returned `252315`. With tiering enabled, the interpreter trace
showed 99 entries into `run` and no interpreted body for the final call.
A control trace of 102 calls to `run(1)` showed 102 interpreter entries
with tiering off
and 99 with it on. The JIT dump produced AArch64 code for `run`.

Across the guarded checks, the [axiom audit](../proofs/jit/CloverJIT/Audit.lean)
reported only `propext`, `Quot.sound` and `Classical.choice`.
`allocation_correct` used only `propext` and `Quot.sound`.

### Open work

- **Scanner and backend fidelity.** Prove that scanning captures every
  MachineSSA use, definition, clobber and edge binding with the right
  timing. For each backend, prove that instruction lowering respects those
  constraints, including preservation of recovery inputs when an instruction
  overwrites a reused operand.
- **Runtime integration.** Continuing compiled safepoints need
  [publication and scanning](jit-reference-maps.md#executable-integration)
  of compiled frames. Compiled Python calls and return adapters
  remain part of the [calling convention work](aarch64-jit-calling-convention.md#cross-engine-calls).
- **Coverage and performance.** Extend generated testing from scanned
  problems to whole MachineSSA graphs. Measure compilation time and emitted
  code before tuning the strategy. Test-only counts of probes, evictions,
  splits, spills and transfers can help explain regressions.
