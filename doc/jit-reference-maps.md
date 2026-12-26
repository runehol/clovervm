# Precise reference maps for compiled frames

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Not started |
| Scope | Writable roots at explicit compiled polls and in callers suspended at collecting calls |
| Owning layers | Lowering assigns map IDs. Allocation publication selects roots. The backend binds maps to machine PCs. The runtime walks frames and repairs roots. |
| Validated against | `064e4b95` (2026-12-26), including the merged register allocator from [#322](https://github.com/runehol/clovervm/pull/322) |
| Supersedes | N/A |

A reference map lists the **writable cells the collector must repair**
at one compiled stop. If a value moves, the next instruction that uses
it must read the repaired copy. A stale copy in a dead location is harmless.

| Stop | State to preserve | Possible map entries |
|---|---|---|
| Active poll | The current frame resumes at the poll continuation | Tagged spills, incoming parameters and saved GPRs |
| Suspended call | The caller resumes after the callee returns | Tagged spills and incoming parameters |

The frame walker visits the [caller code cell](#protecting-the-frame-header)
separately. [Side exits](jit-side-exit-lowering.md) reconstruct Python
state. A reference map needs no variable names, interpreter destinations
or boxing recipes. A value needed only by a later side exit still counts
as live. The [transition executor](jit-transition-program.md) runs
without safepoints.

## Which cells need repair?

Select a cell when a single tagged value lives there across the entire
stop. A call consumes argument copies on entry and produces its result
on return. Neither belongs in the suspended map. A separate copy of an
argument needed after return does. A poll has no operands or results,
so every live tagged value survives it.

### A call followed by a poll

Suppose a caller passes `a` in `x0` and needs it again after the call.
It saves `a` in `SpillSlot(-8)`, receives the result `b` in `x0`, then
reloads `a` into `x2`. Both values are live at the following poll.

| Location | During the call | At the poll |
|---|---|---|
| `SpillSlot(-8)` | Repair `a` | Dead after the reload |
| `x0` | Argument consumed, result pending | Repair `b` |
| `x2` | No surviving value | Repair `a` |
| `SpillSlot(-16)` | Unboxed double, leave unchanged | Still unboxed |

The slice in `SpillSlot(-8)` may have **zero occurrences**. Its store and
reload establish its lifetime. Scanning only instruction operands would
miss the one cell the caller needs repaired. If recovery could still
read the spill at the poll, both the spill and `x2` would need repair.

### One rule for both kinds of stop

Use the allocator's [position numbering](jit-register-allocation.md#position-numbering)
and [minimum coverage](jit-register-allocation.md#minimum-coverage).
For a stop, let E be Early, L be Late and N be the next Early position.
After incoming transfers, consider each assigned slice. One clipped
interval must satisfy all three conditions.

```text
bundle.type == GPR64Tagged
and interval.start <= E
and interval.stop >= N
```

Intervals are half-open. An interval ending at N qualifies. Two touching
intervals in the same slice must stay separate. An argument in `x0` over
`[E,L)` and a result in `x0` over `[L,N)` can occupy the register continuously
without either value surviving the call. Testing the union of coverage would
incorrectly report a root.

The [instruction constraints](#aarch64-allocation-constraints) make this
test sufficient. In the example, the spill covers `[E,N)` exactly.
The collector repairs it before the reload at N.

## First milestone through Machine IR

Start with constructed Core graphs containing fully adapted calls. End
with a verified Machine graph whose dump shows the transfers, map ID
and writable locations at each stop. The [implementation checklist](jit-reference-maps-implementation.md)
tracks the changes and their prerequisites.

| Stage | Responsibility |
|---|---|
| [Core to MachineSSA](#core-to-machinessa-lowering) | Give each stop an ID and an empty map in the CFG. |
| [AArch64 constraints](#aarch64-allocation-constraints) | Fix argument and result locations and reserve clobbered cells. |
| [Allocation](#constructing-maps) | Record stop positions, assign locations and populate maps during publication. |
| [Materialization](#materializing-machine-ir) | Insert transfers and attach the populated array to the Machine CFG. |
| [Verification](#compiler-verification) | Check the graph and simulate relocation through the next reads. |

[Executable integration](#executable-integration) comes later. This
milestone needs no new Semantic IR, call specialization, bytecode
translation, fused entry, machine PC binding or runtime table format.

## Reference maps in the IR

Core instructions describe what can happen during execution. None carries a
map. Core-to-MachineSSA lowering gives each potential stop a
graph-local `ReferenceMapId` attribute. Declare the mapped variants in
[`instruction.def`](../src/jit/instruction.def) for both MachineSSA and
Machine.

| Core operation | MachineSSA and Machine | Map |
|---|---|---|
| `Poll` | `PollWithRefMap` | Required |
| `ManagedCall` | `ManagedCallWithRefMap` | Required |
| `ManagedClosureCall` | `ManagedClosureCallWithRefMap` | Required |
| `NativeCall` | `NativeCallWithRefMap` | Required |
| `NoSafepointCall` | `NoSafepointCall` | None |
| `BoxF64` | `BoxF64` | None |

The opcode determines whether the ID attribute exists. There is no
sentinel or optional field. Even a stop with zero roots owns an ID.
Unlike a snapshot, a map introduces no operands or uses.

### Safepoint effects

Add `EffectProfile::MayEnterSafepoint` as an independent bit in
[`EffectProfile`](../src/jit/instruction.h). It means execution can reach
a safepoint directly or through a callee. A collection need not occur.

**Every MachineSSA or Machine instruction carrying `MayEnterSafepoint`
must carry exactly one `ReferenceMapId`.** This applies to every opcode,
including instructions introduced by later rewrites. Core carries the
effect alone. If lowering expands a Core instruction into several
potential stops, give each stop its own ID.

The mapped rows above carry the effect in Core and retain it alongside
their other effects through Machine IR. Use `NativeCall` by default.
Use `NoSafepointCall` only when neither the helper nor anything it calls
can reach a safepoint. Allocation alone does not imply collection.
For example, the current `BoxF64` helper allocates without collecting.

**Exception handling is independent of safepoint eligibility.** The choice
between `NativeCall` and `NoSafepointCall` depends only on whether execution
can reach a safepoint. Neither opcode guarantees that the helper cannot
raise. Until the JIT supports exception propagation and unwinding,
[production translation](../src/jit/core_bytecode_translator.cpp) continues
to reject raising helpers independently of the safepoint check.

Both native call families retain `EffectProfile::MachineState` through
lowering. A helper can mutate state even when it cannot collect and its
result is unused. [Dead-code elimination](../src/jit/dead_code_elimination.cpp)
must preserve that call.

Optimizers must retain a reachable poll even though it produces no value.
Scheduling within its block must respect effect ordering and keep raw
movable pointers and derived addresses from crossing the poll. The effect
is visible before lowering assigns a reference map ID.

### Call instructions and lowering

Core replaces the existing [`PythonCall`](../src/jit/instruction.def)
with two managed families. Their arguments are already adapted to the
target's parameter order. [Specialization before Core](#specialization-before-core)
will establish these preconditions when bytecode translation supports calls.

The `compiled_target` attribute holds a resolved
[`JitCodeObject *`](../src/jit/jit_code_object.h). Lowering preserves
this attribute. Neither the `Function` nor the callee's `CodeObject` is
a call operand. The target identifies the compiled entry and spill
extent without imposing a register constraint. Keep the tagged result
and `interpreter_return_pc_offset` attribute. The
[interpreter continuation](jit-compiler-and-ir.md#planned-python-calls)
identifies where the caller resumes in bytecode. The reference map
identifies writable roots while the caller is suspended. Neither field
can reconstruct the caller's interpreter state on its own.

The examples pair each Core call with its lowered form.
`NoSafepointCall` keeps the same form throughout.
Parentheses contain value operands and braces contain attributes.
Each managed form has its own [instruction family](jit-instruction-representation.md).
`ManagedClosureCall` and its lowered form declare `closure` as a fixed,
named `TaggedValue` operand before the variadic `arguments` range.
`ManagedCall` and its lowered form have only the variadic range.
In both cases `arguments()[0]` denotes the first adapted argument when
present. A zero-argument closure call still has a closure operand.

```text
ManagedCall(args...)
    { compiled_target, interpreter_return_pc_offset }
ManagedCallWithRefMap(args...)
    { compiled_target, interpreter_return_pc_offset, reference_map_id }

ManagedClosureCall(closure, args...)
    { compiled_target, interpreter_return_pc_offset }
ManagedClosureCallWithRefMap(closure, args...)
    { compiled_target, interpreter_return_pc_offset, reference_map_id }

NativeCall(args...)                      { target }
NativeCallWithRefMap(args...)            { target, reference_map_id }

NoSafepointCall(args...)                 { target }
```

Both native forms use the same fixed-arity helper convention. The target
names a function taking an implicit `ThreadState *` followed by zero or
more tagged `Value` arguments and returning one tagged `Value`. The IR
argument range contains only the explicit values. Lowering preserves the
target, arguments and result.

Keep operations with unboxed inputs or results as dedicated instructions.
For example, [AArch64](../src/jit/aarch64_cfg_emitter.cpp) emits a direct
payload load for `UnboxF64`. The `BoxF64` helper takes its double in `d0`
and returns a tagged value in `x0`. Neither requires a general native
signature descriptor.

None of these calls takes a snapshot for GC. Each side exit owns its
recovery state independently of the reference map.
If an exception requires reconstruction of a suspended caller, exception
lowering must provide that recovery state separately. A reference map
cannot supply it, and recovery must never replay a committed call.

### Representation and ownership

A `ReferenceMap` is a first-class IR data structure. Each entry describes
one writable cell containing a live tagged value. Use the allocator's
[`PhysicalLocation`](../src/jit/physical_location.h) directly for both
registers and stack slots. The runtime encoder can later separate
registers from stack slots.

```cpp
struct ReferenceMap
{
    std::vector<PhysicalLocation> locations;
};

using ReferenceMapId = DenseId<ReferenceMap>;
```

Each [`ControlFlowGraph`](../src/jit/control_flow_graph.h) at MachineSSA or
Machine level owns its own `std::vector<ReferenceMap>`. An instruction
stores only the index. Read the map with
`graph.reference_map(instruction.reference_map_id())`. Published graphs
expose locations as `std::span<const PhysicalLocation>`. The opcode gives
the stop kind and the emitter supplies the PC.

| IR level | Instruction | CFG array |
|---|---|---|
| Core | No map ID | No maps |
| MachineSSA | Mapped variants carry an ID | Empty map at every allocated index |
| Machine | Same immutable instruction and ID | Physical locations for each surviving stop |

**ID allocation.** For direct construction the [graph builder](../src/jit/graph_builder.h)
appends an empty map and returns its index. During a rewrite,
[`RewriteContext::allocate_reference_map()`](../src/jit/graph_rewriter.h)
stages an empty entry and returns the existing array size plus the number
of previously staged entries. Check that the index fits the ID type.
Append staged entries in order when committing the rewrite.

**MachineSSA rewrites.** In-place rewrites preserve the existing array.
Retained instructions keep their IDs. New stops,
including clones, append fresh entries. Removing a stop leaves its entry
unused. Never compact the array while reusing instructions. For example,
if a rewrite removes stop #1 from a graph with #0, #1 and #2, the next
stop gets #3. The array has four entries and three owners.

A live stop with zero roots and an unused index both have empty vectors.
Drive emission from the surviving instructions. Each gets a PC entry
even when its map is empty. An unused index gets none.

### Core to MachineSSA lowering

After Core optimization, the backend calls `lower_to_machine_ssa(session, graph)`.
This target-independent pass owns the decision about which instructions
to sink, side-exit planning and the transition to MachineSSA. Its caller
supplies only the session and the optimized Core graph.

1. Run `select_side_exit_sunk_instructions(graph)` on the final Core graph.
   Use that selection to [plan side exits](jit-side-exit-lowering.md#lowering-boundary)
   against the original instruction IDs and uses. Keep both the selection
   and plans local to the pass.
2. Run one [graph rewrite](../src/jit/graph_rewriter.cpp) targeting MachineSSA.
   Remove sunk definitions from executable order and lower their owners
   using the plans. Lower polls and collecting calls to their `WithRefMap`
   variants, allocating an empty map as each stop is created. Keep other
   instructions legal at both levels, including `NoSafepointCall` and
   `BoxF64` when it remains on the main path.
3. Commit the rewritten graph and its map entries together, then verify
   MachineSSA. The [AArch64 backend](../src/jit/aarch64_backend.cpp)
   applies link-register preservation and target constraints afterwards.

Use original callback inputs so side-exit plans still match their owners.
The rewriter redirects all uses of replaced definitions, including edge
arguments and recovery arguments.

## AArch64 allocation constraints

A poll has no operands, results, temporaries or register clobbers.
A collecting call consumes its arguments Early and defines its result
Late. Both kinds of stop clobber the [outgoing argument area](#outgoing-argument-locations)
Late.

A tagged Late use or Early definition could cover `[E,N)` without
surviving a call. Keep such uses and definitions out of mapped calls.
For example, put a pre-call guard and its recovery uses in a separate
instruction. Reject unsupported timing during compilation.

Each mapped call reserves all allocatable registers at Late.
A fixed Late result already reserves its register. Omit it from the
clobber set to avoid a [constraint collision](../src/jit/allocation_constraints.cpp).
The [platform call clobbers](../src/jit/aarch64_allocation_constraints.cpp)
used by current non-collecting helpers leave preserved registers available
and are insufficient for mapped calls. A tagged register surviving a
collecting call is an allocation error.

### Managed calls

Use `x0` through `x7` for the first eight adapted arguments. For each
subsequent argument `i` (zero-based), use `OutgoingCallArgument(8 * (i - 8))`.
All arguments are Early fixed uses.
The tagged result is a Late definition in `x0`. The resolved target
supplies the entry address. [Caller-owned frame setup](#caller-owned-frame-setup)
accounts for the code object.

The guarded target determines the free-variable count. Two functions
sharing code can have different closure tuples, so take the tuple from
the resolved function instance.

| Target | Core family | Constraint on `x20` |
|---|---|---|
| No free variables | `ManagedCall` | No input |
| Has free variables | `ManagedClosureCall` | Early fixed use of the tagged closure tuple |

Both forms clobber `x20` Late. The closure consumes no ordinary argument
register.

**There is no fixed `x24` input for a compiled managed call.** It remains
allocatable and is clobbered Late. This leaves the
[interpreter boundary convention](aarch64-jit-calling-convention.md#boundary-representation)
unchanged.

### Native calls

| AArch64 location | Role |
|---|---|
| `x0` before the call | The backend copies `ThreadState *` from `x25` after argument transfers. No SSA operand or allocator use is needed. |
| `x1` through `x7` | Early fixed uses for explicit arguments 0 through 6 |
| `x0` at Late | Fixed tagged result |

While managed and native stacks are separate, AArch64 constraint
construction rejects either native form with more than seven explicit
arguments before allocation. Only managed calls pass arguments in
`OutgoingCallArgument`. A materialized store can therefore select its
base from the area alone, even when separated from the call. Once the
stacks are unified, native arguments beyond `x7` can use the same area.

The current [restricted trusted-handler calls](aarch64-jit-calling-convention.md#restricted-trusted-handler-calls)
fit `NoSafepointCall`. It uses platform clobbers and has no map.
`NativeCallWithRefMap` follows the same stack-only map and register
reservation rules as both managed call forms.

### Stack areas

Use the existing [StackLocationKind](../src/jit/physical_location.h) as
the storage area. Rename `LocalOrTemporary` to `FrameHeader`. Locals and
temporaries that need stack storage use spill slots.

| Area | AArch64 byte displacement | First cell |
|---|---|---|
| `FrameHeader` | From FP, increasing | `FrameHeader(0)` |
| `IncomingParameter` | From FP, above the four-word header | `IncomingParameter(32)` |
| `SpillSlot` | From FP, growing down | `SpillSlot(-8)` for an eight-byte spill |
| `OutgoingCallArgument` | From the managed call-time SP, increasing | `OutgoingCallArgument(0)` |

Within one frame, identify a cell by its area and signed byte displacement.
Different areas are disjoint. Within an area, compare offsets for cell
identity and byte ranges for overlap. Apply this rule in allocation,
occupancy, transfer resolution and the Lean model. For example,
`FrameHeader(0)` and `OutgoingCallArgument(0)` have different bases.

Across a managed call, the caller's `OutgoingCallArgument(0)` and the
callee's `IncomingParameter(32)` deliberately name the same address.
The callee's FP is 32 bytes below the caller's call-time SP.

### Incoming parameters

Both polls and suspended calls must support live tagged
`IncomingParameter` and `SpillSlot` cells. For managed argument `i >= 8`,
the callee uses `IncomingParameter(32 + 8 * (i - 8))`.
Only actual live parameter cells qualify. Exclude padding, frame-header
cells and stale argument homes left by an entry thunk.

For example, if a function receives a parameter on the stack and keeps
it there across a nested call, its suspended map includes that incoming
cell. Passing the value onward does not by itself make the outgoing
argument a second surviving root in the caller. The callee or adapter
takes responsibility for its incoming arguments before it can collect.

### Outgoing argument locations

Core keeps argument transport opaque. Call operands give adapted values
in logical order. The target backend determines physical locations and
the maximum outgoing area while building constraints. AArch64 uses a
[reserved call frame](aarch64-jit-calling-convention.md#planned-compiled-argument-window).
The first stacked argument is at offset zero from the call-time SP.
The interpreter's register numbering and parameter layout never enter
this calculation.

- Each stacked argument has an Early fixed use. The allocator may stage
  the value before the call, including on an incoming edge. The area
  stays explicit on every materialized load and store.
- Compute the union of outgoing cells used by the function. On AArch64
  with uniform eight-byte arguments, the maximum stacked argument count
  suffices. At every `MayEnterSafepoint` instruction, including a poll or
  a call with no stacked arguments, reserve each cell with a Late clobber.
  Also model any non-collecting operation that overwrites the same area.
  No outgoing cell can carry a reference across a stop.

The [scanner](../src/jit/regalloc/live_range_scanner.cpp) currently
generates register clobbers only. Extend the constraint representation
and scanner to reserve fixed stack cells even when the register clobber
set is empty. A clobber is a Late definition with no uses. Keep that
restriction when extending the [C++ validator](../src/jit/regalloc/problem.cpp)
and [Lean model](../proofs/jit/CloverJIT/Allocation/Problem.lean).

### Resolving stack locations

Only `OutgoingCallArgument` needs late resolution. Keep the existing
[spill allocation](../src/jit/regalloc/spill_region.h) and the signed
FP-relative offsets of spills, header fields and incoming parameters.
[Emission](../src/jit/aarch64_cfg_emitter.cpp) and
[side-exit bindings](../src/jit/aarch64_transition.cpp) can use those
displacements directly. Both kinds of reference map contain only
FP-relative stack cells.

Keep outgoing offsets relative to the managed call-time SP throughout
Machine IR, including inserted loads and stores. When adding executable
support, use the [reserved call frame](aarch64-jit-calling-convention.md#planned-compiled-argument-window)
to resolve every outgoing access before checking its displacement or
encoding it. Convert the allocator's spill extent from `Value` slots to
bytes once. For spill bytes S and aligned outgoing bytes A, the FP-relative
displacement of `OutgoingCallArgument(d)` is `-align_up(S, 16) - A + d`.

For example, with 48 spill bytes and 32 reserved outgoing bytes,
`OutgoingCallArgument(8)` resolves to FP − 72. `SpillSlot(-8)` stays at
FP − 8 regardless of either extent. Include alignment and outgoing space
in capacity checks before any argument store can execute. Keep the spill
extent separate from that reservation.

An outgoing cell can also be a source for interpreter recovery. A
[guard's recovery operands](../src/jit/aarch64_allocation_constraints.cpp)
accept `AnyLocation`, so a value staged for a later call can already
occupy an outgoing cell when the guard fails. Resolve that cell against
the final layout before constructing the side-exit binding. Passing its
raw offset to the transition program would read from the wrong base.

The [Lean storage law](../proofs/jit/CloverJIT/Allocation/Feasibility.lean)
currently identifies equal-width stack cells by offset alone. Include
the area in that comparison. [Frame layout](../proofs/jit/CloverJIT/Allocation/FrameLayout.lean)
must preserve the identity of a spill across typed accesses and the
disjointness of distinct physical regions.

## Constructing maps

Derive the allocation type from the value representation. Include uses
on the execution path and in later recovery. Only `GPR64Tagged` slices
contribute roots. Unboxed integers, doubles and non-GC pointers need no
repair. A raw movable heap pointer or derived address must be recomputed
from a repaired base if needed after a stop.

Merging ranges and connecting block edges require equal allocation
types. A slice inherits its bundle's type. `GPR64Raw` and `GPR64Tagged`
can reuse the same register or spill at disjoint times.

### Record sites during live-range scanning

The [scanner](../src/jit/regalloc/live_range_scanner.cpp) already visits
each instruction in [position order](../src/jit/regalloc/numbering.h).
In `scan_instruction`, append one entry per `MayEnterSafepoint` instruction,
including an operand-free poll. Record its Early position even when the
instruction produces no occurrences.

```cpp
struct ReferenceMapSite
{
    Position position;
    ReferenceMapId id;
};
```

Add `std::vector<ReferenceMapSite>` to [`ScanResult`](../src/jit/regalloc/live_range_scanner.h).
Move it through [`AssignedProblem`](../src/jit/regalloc/allocator_internal.h)
alongside the packed problem and assignment state. Packing, splitting and
placement never consult it. The vector is already sorted by position. A
rewrite can reorder or remove stops, so neither the ID order nor the array
size tells us which stops a slice covers.

### Populate maps in the existing publication loop

The [allocation driver](../src/jit/regalloc/allocator.cpp) passes
[`publish`](../src/jit/regalloc/publication.cpp) a borrowed span of sites
and the source CFG's map array size. Keep publication independent of the
graph. [Graph-free fixtures](../tests/allocation_differential/main.cpp)
can supply an empty span and zero count.

Add `std::vector<ReferenceMap> reference_maps` to
[`RegisterAllocationPlan`](../src/jit/regalloc/publication.h) alongside
the occurrence assignments and transfer plan. Resize it once to the
source array size, including unused indices. A graph with no surviving
sites skips all map work after that initialization.

Use the existing loop over the final partitions in
[`AllocationState`](../src/jit/regalloc/allocation_state.h). Immediately
after obtaining `state.slice_assignment(id)`, before iterating over the
slice's occurrences, apply the following rule. The location here is the
assigned `PhysicalLocation` for the entire slice.

```text
if sites is nonempty and bundle.type == GPR64Tagged:
    for each clipped interval [start, stop) in slice.coverage:
        site = first site with position >= start
        while site exists and next(site.position) <= stop:
            if location is not in FrameHeader:
                record location in result.reference_maps[site.id]
            advance site
```

Iterate [`slice.coverage.interval(bundle, index)`](../src/jit/regalloc/coverage.h)
from `first_interval` through `last_interval` inclusive. Binary-search the
sites for each interval. This handles gaps and touching definitions and
visits a slice even if it has zero occurrences. It requires no extra
traversal of the graph or the assigned slices.

Record each tagged GPR, spill or live incoming parameter by value.
Skip `FrameHeader` locations. The [frame walker](../src/memory/managed_frame_roots.h)
visits the tagged caller code cell at `FrameHeader(16)` exactly once,
independently of SSA liveness. The other header words are raw. Apply
this exclusion to the location only. A live copy of the caller code in
a spill or a poll register still needs its own entry. Reject other
unsupported fixed cells. Map entry order has no significance.

### Example with reordered IDs

For example, suppose the scanner records the following sites after a
rewrite. The source array has four entries and #1 is unused.

| Early position | Instruction | ID |
|---|---|---|
| 8 | `PollWithRefMap` | #2 |
| 10 | `ManagedCallWithRefMap` | #0 |
| 14 | `PollWithRefMap` | #3 |

A tagged slice in `x3` covering `[6,10)` contributes to #2. Its successor
in `SpillSlot(-8)` covers `[10,12)` and contributes to #0 even if its only
purpose is to carry the value between a store and a reload. If the
reloaded value dies before position 14 and no other tagged values are
live there, #3 is a valid empty poll map. Both #1 and #3 have empty
vectors, but only #3 has a poll instruction. Two separate intervals
`[8,11)` and `[11,14)` would each fail the call's `[10,12)` test.

A schematic Machine dump for this example omits unrelated operands.
The inserted copies have no positions in the original site list.

```text
PollWithRefMap         #2  { x3 }
RegisterStoreStack     SpillSlot(-8) <- x3
ManagedCallWithRefMap  #0  { SpillSlot(-8) }
RegisterLoadStack      x5 <- SpillSlot(-8)
... last use of x5 ...
PollWithRefMap         #3  {}
```

## Materializing Machine IR

### Publish the Machine graph

Move the completed array from the plan through
[`RegisterAllocation`](../src/jit/regalloc/allocator.h) into the Machine
graph under construction. Discard the site list after publication.
The original MachineSSA graph keeps its empty maps.

Install the maps before [`GraphBuilder::finalize()`](../src/jit/graph_builder.cpp)
verifies and publishes the graph. Reuse the original mapped instructions.
The [materializer](../src/jit/cfg_materializer.h) emits the scheduled
copies before the stop and never recomputes the locations. Finish the
entire parallel move sequence before observing a stop. Scratch registers
used to break cycles never enter a map.

[`RegisterAllocatedCFG`](../src/jit/emission_assignments.h) refers to the
published Machine graph. The [backend](../src/jit/aarch64_backend.cpp)
borrows the maps from that graph. No allocator positions or references
to slice storage escape into Machine IR.

Print the ID alongside the MachineSSA instruction and the assigned
locations alongside the Machine instruction. A Machine peephole rewrite
must preserve the root locations at each stop or rebuild its map. Keeping
the same ID does not justify moving a poll across a spill or reload.

### Joins and backedges

Suppose a loop header expects tagged `p` in `x1` and unboxed `n` in `x2`.
The entry edge can bring them in reversed registers and swap through
scratch. A backedge can load `p` from a spill and leave `n` in `x2`.
After the transfers, both paths must establish every demanded live-in
value in its assigned location with the agreed type. Dead copies may
differ. A header poll needs one map and selects only `x1` for this pair.

A poll on an edge needs a distinct instruction at a defined boundary,
for example in a separate edge block. A stop halfway through a swap could
leave the only live reference in scratch. Supporting that would require
a different contract.

### Protecting the frame header

[Ordinary placement](../src/jit/regalloc/requirements.cpp) offers only
pool registers and allocator spill slots. [Spill preferences](../src/jit/regalloc/probe_order.cpp)
cannot select a header cell either. Packing can still propagate a fixed
header assignment to a block parameter. If one edge supplies the caller
code and another supplies an unrelated tagged value, the second edge
could overwrite the caller code.

Allocator-generated copies may read the frame header. They must never
write it. In [`MaterializedBlockBuilder::emit_copies`](../src/jit/cfg_materializer.cpp),
check each resolved `StoreStack` destination before constructing
`RegisterStoreStack`. If its kind is `FrameHeader`, call `fatal` in both
Debug and Release. This is an internal compiler invariant. Keep packing,
allocation types and publication unchanged for this check.

The check runs after transfer composition and parallel move resolution.
An identity transfer that disappears needs no check. Explicit frame setup
and [link-register preservation](../src/jit/aarch64_link_register_preservation.cpp)
use separate operations outside this copy path.

## Shared AArch64 lowering entry point

Split [`compile_to_aarch64()`](../src/jit/aarch64_backend.cpp) at the
boundary immediately before emission. Expose the first part in the
[backend header](../src/jit/aarch64_backend.h) for both production and tests.

```cpp
[[nodiscard]] Result<RegisterAllocatedCFG, AArch64CompilationError>
lower_to_aarch64_machine_ir(CompilationSession &session,
                            ControlFlowGraph &graph,
                            const JitCompilerOptions &options);
```

The input is an optimized Core graph. Run the following steps in order.

1. Call `lower_to_machine_ssa(session, graph)` in place.
2. Insert AArch64 link-register preservation, accounting for calls, helpers
   and the poll slow path. Notify `on_machine_ssa_ir` if present.
3. Build AArch64 allocation constraints and call
   `regalloc::allocate_and_materialize`.
4. Notify `on_machine_ir` with the published Machine graph and effective
   assignments, then return the allocated CFG with its spill extent and
   outgoing area size.
   The session must outlive all use of the graphs.

Propagate lowering and allocation failures to the caller. This entry
point needs no code cache, assembler or side-exit thunk. The production
wrapper calls it, passes the result to
[`emit_aarch64_from_cfg()`](../src/jit/aarch64_cfg_emitter.cpp) and retains
the spill extent with the emitted code. Each observer runs only once.

### Failure handling

Return a compilation error for valid input that the backend cannot
support. Propagate it to the caller so execution can fall back to the
interpreter. For example, AArch64 constraint construction returns an
error for a native call with eight explicit arguments. Until executable
support lands, keep production translation on its supported subset and
reject unsupported opcodes before emission in both Debug and Release.

A broken compiler invariant is fatal. Check each site's `ReferenceMapId`
against the source map count when recording it, before publication can
index the array. Call `fatal` on an invalid ID in both Debug and Release,
even for a stop with no roots. The [graph rewriter](../src/jit/graph_rewriter.cpp)
runs its verifier only in Debug. Use the existing [CFG verifier](../src/jit/cfg_verifier.cpp)
for the remaining structural checks.

## Compiler verification

At a stop, simulate relocation by rewriting only the selected cells and
structural roots. Every subsequent transfer, reload or recovery read
must observe the relocated value. Live untagged values must survive
unchanged. The allocator's value-flow proof covers ordinary transfers.
Reference maps additionally depend on scanning, timing and root selection.

### Graph checks

The [CFG verifier](../src/jit/cfg_verifier.cpp) checks the following
properties of the published graph.

- In MachineSSA and Machine, check every instruction carrying
  `MayEnterSafepoint` for an in-range ID unique among live owners.
  Check the effect independently of the list of known mapped opcodes
  so a new safepoint cannot silently escape verification. Unused array
  entries are allowed.
- MachineSSA entries are empty. In Machine IR both stop kinds may name
  spills and incoming parameters. Only polls may also name GPRs. Check
  this on the owning opcode, so the temporary site list needs no stop kind.
- Reject duplicate physical cells in a map.

The backend checks register eligibility and frame bounds once the
target layout is available. Validate incoming cells against the parameter
window and spills against the spill extent.

### Test setup

Build Core graphs with [`GraphBuilder`](../src/jit/graph_builder.h).
Run [Core optimization](../src/jit/core_ir_optimization.h) when testing
effect retention. Pass the optimized graph to the shared lowering entry
point and inspect the returned Machine graph directly. Use the same
constraints and materializer as production. Include a negative test that
the emission path rejects unsupported mapped instructions.

### Lowering and ownership

- Check that rewriting a definition redirects all uses of its result,
  including edge and recovery arguments.
- Check that lowering preserves `MayEnterSafepoint` and gives each
  resulting stop its own ID. Reject a MachineSSA or Machine instruction
  carrying the effect without an ID. Check that dead-code elimination
  retains an operand-free poll and both native call forms with unused
  results. Check separately that production translation rejects a helper
  marked only with `TrustedHandlerEffects::Raise`.
- Check IR-level legality and unique, in-range IDs among surviving stops.
  Remove and clone stops, then check that new IDs append after unused
  entries. Verify that materialization leaves MachineSSA maps empty and
  preserves call result uses.
- In Release as well as Debug, verify that an out-of-range site ID faults
  before publication, including when no tagged slice covers the stop.

### Calls and frame layout

- Check that managed calls have no fixed `x24` input and clobber it Late.
  Check that only closure calls require an Early `x20` input and that both
  forms clobber it Late. Test zero and multiple arguments for both
  families. Check that lowering preserves the target and return PC and
  that the closure never shifts argument register numbering. Exercise
  distinct closures sharing a code object.
- For both native forms, accept seven explicit arguments in `x1` through
  `x7` and a Late result in `x0`. Check that eight arguments produce a
  recoverable compilation error. Only the collecting form owns a map
  and reserves all allocatable registers. For both managed forms, verify
  that the ninth explicit argument uses outgoing offset zero.
- Keep the caller code in its fixed header cell across a join and check
  that the map omits the cell. Repeat with a live copy in a poll register
  or a spill across a call and check that the map includes the copy.
- Force a mixed-input join whose edge would store another tagged value
  into `FrameHeader(16)`. Check that materialization faults. Cover a split
  store too. Header loads and eliminated identity copies must succeed.
- Check outgoing area reuse across calls of different arities, odd
  stack argument counts and a poll before a call. Verify that caller
  offset 0 and callee offset 32 resolve to the same address.
- Keep `IncomingParameter(32)` and `SpillSlot(-8)` live together at both
  stop kinds. Check that both appear in the map and that a dead parameter
  home disappears from the next map. Vary the outgoing reservation and
  confirm that the spill displacement stays fixed.

### Publication and materialization

- Check that a tagged result defined Late is absent from its own call's
  map even when it reuses the register of an Early argument.
- [Scanner tests](../tests/test_jit_allocation_scanner.cpp) should check
  an operand-free poll, reordered IDs, removed stops and unmapped helpers.
- [Publication tests](../tests/test_jit_allocation_publication.cpp) should
  compare the slice-first implementation with a site-first reference
  calculation over all clipped intervals. Include a transfer-only spill,
  touching definitions, repeated arguments, recovery-only uses, holes
  and spill reuse by a double.
- [Integration tests](../tests/test_jit_allocation_integration.cpp) should
  check the actual [materialized copies](../tests/test_jit_cfg_materializer.cpp)
  and [printed maps](../tests/test_jit_ir_print.cpp). At a stop, replace
  the tagged values in the selected cells with distinct relocated values.
  Follow the next reloads and recovery reads and check the values they
  consume. Leave stale copies untouched so a wrong source is observable.
- Exercise both incoming edges of a join, a swap and a loop backedge.
  Confirm that a dead stale copy is never read.

### Differential tests for stack areas

Carry the area through both C++ and Lean fixture formats, from parsing
to comparison of physical storage. Update the [allocator fixtures](../tests/allocation_differential/format.cpp)
and [Lean allocator model](../proofs/jit/CloverJIT/AllocationDifferential/Target.lean)
to include the area in fixed-cell identity and interference checks.
The [materializer fixtures](../tests/materializer_differential/format.cpp)
already encode a stack kind. Preserve it in the
[Lean materializer model](../proofs/jit/CloverJIT/MaterializerDifferential/Target.lean)
when projecting accesses to storage. Use the four area names consistently
in both suites.

Carry the same identity through the Python test tools. Include the area
in the [allocator comparator](../tests/allocation_differential/compare.py)
when normalizing fixed cells and checking for identity moves or duplicate
destinations. In the [materializer fixture generator](../tests/materializer_differential/strategies.py),
group aliases and track access types by area and offset. Generate equal
offsets in different areas deliberately.

Exercise both cases in each suite and in the
[publication alias test](../tests/test_jit_allocation_publication.cpp).

- **Different areas, equal offsets.** With five stacked arguments,
  require a copy from `IncomingParameter(32)` to `OutgoingCallArgument(32)`
  while `SpillSlot(-8)` stays live. In the allocator, the Late clobber
  must leave the incoming cell and spill intact.
- **Same area, same cell.** An identity transfer emits no move.

## Executable integration

Compiled code can resume after collection only when the emitted PC,
published frame and runtime walker agree with the map on the owning
instruction.

Start with [one executable poll](#first-executable-poll) in a frame
entered from the interpreter. Direct managed calls, fused closure entry
and native reentry can follow separately. The [encoding sketch](#provisional-aarch64-encoding)
is provisional.

### Finding a map from a stopped frame

At a managed call, the [caller](#caller-owned-frame-setup) stores its own
tagged `CodeObject` in the callee's [frame header](../src/bytecode/code_object.h#L505-L509).
The walker uses that owner to find the caller's compiled table and the
saved return PC to select an entry. The active poll publishes its own
owner.

Follow the bytecode exception table's division of work. The
[builder](../src/bytecode/code_object_builder.cpp#L1448-L1471) reserves an
entry by index and attaches relocations to jump targets. The
[code object](../src/bytecode/code_object.h#L704-L715) owns the finished
table and looks up a PC offset. A compiled table belongs to the particular
`JitCodeObject` whose machine code established the frame.

There is one important difference. [Exception dispatch](../src/runtime/interpreter.cpp#L628-L642)
subtracts one from a continuation offset to find a protected bytecode
range. A reference map describes **one exact continuation PC**. Use the saved
PC directly. A miss is a broken VM invariant, even if the preceding map is
empty or only one instruction away.

### Registering continuations

For each emitted stop, record its `ReferenceMapId`, the kind implied
by its opcode and a continuation label. These bindings belong to one
[emission attempt](../src/jit/aarch64_cfg_emitter.cpp). If near literal
addressing fails, discard the bindings and generate fresh labels for the
far addressing attempt. Both attempts read the same immutable logical maps.
Resolve the labels and encode the table only after emitting the main code
and out-of-line paths and completing layout. Runtime lookup uses the PC
and stop kind. The compile-time ID need not survive serialization.

- **Call.** Bind the label immediately after the instruction that sets the
  return address, before any reload or result move. On AArch64 this is the
  address written to `x30` by `bl` or `blr`. If an adapter subsequently
  calls native code, retain the original compiled continuation.
- **Poll.** Give each slow path a call to the shared save stub. Bind the
  label immediately after that call, before branching back to the fast
  path. The stub captures its incoming link before making another call.
  The shared stub's own runtime return PC cannot distinguish poll sites.
  Preserve the function's incoming return address separately, including
  in a function whose only machine call is the poll slow path.

Resolve the pending entries from the [emitter's final fragment starts](../src/jit/machine_code_emitter.h#L301-L333)
after relaxation. For example, a call starting at byte offset 64 can
encode as a four-byte `bl` or four address-building instructions and a
`blr`. The corresponding keys are byte offsets 68 and 84. Recording the
start plus four before relaxation would silently select the wrong PC.

Resolve each entry once, sort by final PC within each kind, and reject
duplicate PCs, unbound labels and invalid locations before making the
code callable. One IR instruction can have multiple machine continuations.
Each needs its own entry and must satisfy the same root contract or be
lowered into separate stops. Carry the completed table through
[code publication](../src/jit/jit_compiler.cpp) with the executable slice.
A failed compilation exposes neither an entry point nor a partial table.

### Walking the table

The walker already knows the stop kind. Only a thread stopped in the
poll stub uses the poll table. A compiled frame suspended below another
frame, including a collecting native transition, uses the call table even
when it is the youngest compiled frame.

1. Obtain the frame's FP, executing code owner and continuation. The poll
   stub must publish the owner explicitly. The backend may load it from
   a tagged pool entry on the slow path. `x24` can hold an allocated
   value in compiled code, so capture live registers before repurposing it.
   For an older caller, use the younger frame's saved caller code object,
   previous FP and compiled return PC, or the adapter's equivalent record.
   The interpreted return PC is a separate field.
2. Validate the continuation's range and alignment. Look up its exact
   displacement in the table for this stop kind. Even an empty map has a key.
3. Visit the selected stack cells and, for a poll, saved GPR cells as
   writable tagged roots. Resume from the repaired storage. Lookup and
   scanning allocate no memory and invoke no managed code.

This lookup relies on [single publication](../src/bytecode/code_object.cpp#L162-L167)
and the [strong reference to compiled code](../src/bytecode/code_object_strong_slots.h#L51)
from the rooted bytecode owner. It requires no global PC registry. Before
allowing replacement or multiple versions, retain the exact executing
version for each activation or provide a version-aware PC index. Searching
the latest version's table would be unsafe.

### First executable poll

The [existing visibility invariant](jit-register-allocation.md#frame-visibility-at-safepoints)
keeps raw spills invisible to GC until the frame returns or completes
recovery. A continuing poll changes that invariant. The first executable
test must collect inside a loop and resume in the same compiled activation
with a relocated object.

1. **Bind real PCs.** Insert `Poll` in the
   [translator](../src/jit/core_bytecode_translator.cpp) at `LoopJump`,
   `LoopJumpIfTrue` and `LoopJumpIfFalse`, before guard or branch lowering.
   Keep it through Core optimization and MachineSSA lowering. Loop depth
   alone cannot identify these sites. Cover both outcomes of conditional
   jumps. Include the slow call in
   [link-register preservation](../src/jit/aarch64_link_register_preservation.cpp).
   The poll preserves allocatable registers and clobbers outgoing slots.
   Its slow call overwrites the link register. Resolve labels after relaxation in
   [finalization](../src/jit/machine_code_emitter.h) and hand the checked
   table to `JitCodeObject` with the code. Keep executable polling disabled
   until the runtime can scan and resume the frame.
2. **Publish a compiled stop.** Give
   [`PublishedFrameState`](../src/runtime/thread_state.h) an explicit
   compiled alternative with managed FP, rooted owner, machine continuation
   and a borrowed writable save image. The current
   [publication path](../src/runtime/thread_state.cpp) validates bytecode
   PCs and derives the frame low address from interpreter slots. A compiled
   stop uses its own PC validation and compiled frame extent. Extend the
   [entry capacity check](../src/jit/aarch64_jit_entry.h) to cover the
   larger of the compiled reservation and interpreter recovery space.
   Keep the save image stable until the runtime withdraws the record,
   before restoring registers or releasing the stub frame. A nested entry
   must preserve the outer publication.
3. **Walk and resume.** The [frame visitor](../src/memory/managed_frame_roots.h)
   scans mapped spills, incoming parameters and saved GPR cells in the
   compiled activation.
   Pass their actual addresses as [`HeapReferenceSlot`](../src/memory/heap_reference_slot.h)
   views. Never run the interpreter locals or continuation scan over raw
   spills. Visit the caller code cell at FP + 16 exactly once as a
   structural root, even if allocation also names that tagged location.
   Exclude that exact cell from the bitmap. A separately live copy in a
   spill or register still needs its own entry. Follow the repaired caller
   code cell and previous FP into the interpreter walk. A standalone test
   frame outside the thread's managed stack requires its own valid
   publication protocol before it may execute a collecting poll.

On the fast path, continue in compiled code. On the slow path, use a
writable save image separate from the side-exit scratch buffer. Save all
allocator-visible GPRs and the live SIMD widths before runtime work, using
reserved scratch registers for the request test and stub dispatch. A poll
has no result to replace the interpreter accumulator. In particular,
`x20` and `x24` may both contain ordinary allocated values. Restore them
from the repaired image. The slow path must service the VM's pending
request without converting the machine PC to a bytecode offset.

Exercise a conditional loop with a request raised **after** compiled
entry, since a pending request at entry selects the interpreter. Make
both the taken and fall-through cases consume relocated values. Check
that a subsequent side exit reconstructs those values, and that the
thread no longer publishes the stub's save image after resumption. A
test that only checks the final Python result can pass by falling back
to the interpreter without ever exercising a compiled stop.

## Executable calls and transitions

### Specialization before Core

A future Semantic IR could retain a general `PythonCall`. Before producing
a managed Core call, specialize the Python call using its inline cache.

- If the cache is cold, the compiled target is unavailable or the
  required adaptation is unsupported, lower the call site to an
  unconditional side exit at the original call. For example, a variadic
  call may require tuple packing that specialization cannot yet perform.
- Otherwise guard the cached assumptions, including callable identity
  or type and any relevant validity dependencies. A mismatch takes a
  pre-call side exit. Both paths resume with the original Python call
  state, before committing the call.
- Use the resolved function to [adapt arguments](function-call-adaptation.md)
  into final parameter order, including receiver insertion and defaults
  where supported. Select `ManagedClosureCall` and extract the instance's
  closure tuple only when the guarded target has free variables.

### Caller-owned frame setup

For a direct compiled call from A to B, **A prepares B's frame header**.
[Frame elision](#future-frame-elision) is a separate proposal.
A can load its own tagged code object from its traced constant pool using
backend scratch. Header setup introduces no additional SSA operands.

| Byte offset from B's FP | Contents |
|---|---|
| +0 | A's managed FP |
| +8 | A's compiled continuation immediately after the call |
| +16 | A's tagged `CodeObject`, a structural root |
| +24 | A's interpreter continuation from `interpreter_return_pc_offset` |

The interpreter continuation at +24 is the [encoded bytecode pointer](../src/runtime/interpreter.cpp#L471-L493)
computed from the offset. The compiled continuation at +8 must match
the label used for A's reference map. The call also produces that
address in `x30`. Coordinate
the header store with [link-register preservation](../src/jit/aarch64_link_register_preservation.cpp)
when implementing emission. The walker must see a complete header before
B can safepoint.

A branches to B's resolved entry. Publication must retain a traced
dependency on B's executable owner for as long as the direct call can
run. An embedded address alone does not keep the target alive. At a poll
B publishes its own owner independently of the caller information in its
header.

### Fused closure entry

Introduce a second entry bytecode, provisionally named
`EnterWithFreeVars`, and remove standalone `CopyFreeVars` from bytecode
generation and interpreter dispatch. Keep plain `Enter` for functions
without free variables, including functions that only create cells for
their own locals. The [current function prologue](../src/compiler/codegen.cpp#L4111-L4130)
already knows which functions need the copy. The
[builder](../src/bytecode/code_object_builder.cpp) can select the opcode
when patching the reserved entry instruction. Both forms can use the
same padded slot-count operand. Read the free-variable count from the
code object.

**Entry invariant.** No side exit or interpreter resume may observe a
partially initialized closure frame. The first recovery boundary follows
the entire entry instruction. This replaces the current
[immediate fallback at `CopyFreeVars`](closure-cells.md) for compiled
closures. Until compiled entry supports the full operation, select the
interpreter before committing to compiled entry.

Both execution modes would use the following order.

1. Initialize the frame. Copy the closure's cell references into the
   first `n_freevars` locals and initialize the remaining slots and
   padding to `not_present`. Compiled code can establish the equivalent
   logical state without writing dead interpreter homes.
2. Poll after the copy. The interpreter publishes the initialized frame
   with the resume PC after the fused opcode. Compiled code uses an
   explicit poll and resumes in the same activation after collection.
   Its map covers live cell references in their assigned locations.
   The tuple can die after its last use. An unconstrained or dead `x20`
   must never be published as a tagged accumulator. Use `not_present`
   for an absent accumulator in the interpreter-visible state.
3. Continue with any `MakeCell` instructions and the body. A subsequent
   side exit must recover the copied cells without repeating entry.

The interpreter and compiled entry must agree on the closure input
even when a pending request selects interpreted entry. Update the
[entry accumulator constraint](../src/jit/aarch64_allocation_constraints.cpp)
to require `x20` only for a closure. Test both modes with collection at
entry. Verify that recovery sees the relocated cells and resumes after
the fused operation.

### Suspended callers and mixed frames

**Suspended caller.** Managed calls preserve no allocator-visible registers.
The caller keeps surviving values in its own managed frame. A callee or
adapter must take responsibility for incoming references before collection
is possible. A consumed argument can disappear from the caller's map.
A separate copy needed after return remains the caller's responsibility.
Fixed VM context follows the [calling convention](aarch64-jit-calling-convention.md).

**Native calls.** `NoSafepointCall` uses the platform ABI directly.
`NativeCallWithRefMap` publishes the suspended managed state through a
transition that follows the [native rooting contract](native-rooting-policies.md).
The walker skips opaque native frames through transition links. No older
compiled root depends on finding a native callee's register save.

**Mixed frames.** Start with the published execution mode. Distinguished
adapter return addresses tell the walker when to switch between compiled
maps and the [interpreter scanner](../src/memory/managed_frame_roots.h).
A side exit into the interpreter above a compiled caller must retain a
recognizable boundary and the caller's original compiled continuation.
Adapter layout and insertion are separate transition work. Keep structural
roots such as the owning code object covered by the frame or publication
contract independently of allocator-managed values.

## Runtime verification

- Emit one key for a live empty map and none for a removed stop. Cover
  the case where every stop has been removed.
- Force a near-to-far emission retry and verify that every PC belongs
  to the successful layout.
- Stage an argument in `OutgoingCallArgument(0)` before a guard that
  captures it for recovery. Force the side exit before the call and
  verify the interpreter receives the staged value. With 48 spill bytes
  and 32 outgoing bytes, the binding must read FP − 80. FP + 0 holds
  the previous frame pointer.
- Force relocation with an active poll above suspended callers and across
  native reentry. Check normal return, exceptional return and a later side
  exit. Exercise both short and expanded call encodings and an empty map.
- Round-trip call-only, poll-only and mixed tables. Check zero-width rows,
  live incoming parameters alongside spills,
  bitmap byte boundaries, both key widths and a PC that
  falls between keys. Verify that two polls sharing one stub select their
  own maps. Reject an invalid call mask before publication.

## Future frame elision

Keep the [four-word header](#caller-owned-frame-setup) as the baseline.
The Machine IR milestone needs neither a global registry nor a change
to frame setup. A promising later direction is to let the callee decide
whether to establish a frame and recover caller state from the saved
return PC on demand.

For a direct compiled call from A to B, the return PC lies in A. A
code-range index could identify the exact executing version of A and
its bytecode owner. Within that version, the same exact continuation key
could select both A's reference map and the interpreter continuation
offset for the call. GC needs the map. Recovery and unwinding can also
use the owner and offset. An ordinary compiled return needs no lookup.

This could reduce a compiled frame record to the previous FP and return
address. A leaf could omit even that record if every stop and exit can
still recover the required state. Before adopting this convention,
specify how to keep code and its bytecode owner alive during lookup,
walk a frameless activation, recognize adapter returns outside compiled
code and establish the interpreter's full frame on recovery.

## Provisional AArch64 encoding

The runtime format must represent live incoming parameters above FP
as well as spills below FP. The following size estimate covers the
**spill-only subset**. Its downward bitmap cannot encode incoming
parameters. Keep the width explicit and the register masks exclusive
to polls when evaluating a complete format. Never drop a live incoming
cell to fit this sketch.

Use one immutable byte vector owned by `JitCodeObject`. An empty vector
means the function has no stops. Otherwise encode the following fields
consecutively in native byte order, without inter-field padding. Read
potentially unaligned integers with fixed-size copies. The table contains
no heap references.

| Field | Encoding |
|---|---|
| Call count C, poll count P | Two `uint32_t` values |
| Bitmap width B | `uint32_t`, in bytes per stop |
| Call keys | C sorted instruction offsets |
| Poll keys | P sorted instruction offsets |
| Stack bitmaps | C call rows followed by P poll rows, B bytes apiece |
| Tagged GPR masks | P `uint32_t` masks, one per poll in poll-key order |

Store each key as the byte displacement from the executable entry divided
by four. Use two bytes per key when the encoded code size is at most
256 KiB and four bytes otherwise. Require a four-byte-aligned continuation
strictly inside the encoded code, so the largest small key is 65535.
The code object already records the encoded size. Padding in the code
allocation never extends the valid range.

For this estimate, bit zero names `fp[-1]`. For a spill with negative
FP-relative byte displacement d, check alignment and compute
`i = (-int64_t(d) / 8) - 1`. Widen before negating and check i against
the compiled spill extent in cells.

Bit i is bit `i % 8` of byte `i / 8`, least significant bit first, and
selects `fp[-1 - i]` using a signed cell index. Holes, padding and unused
high bits in the last byte are zero. The walker visits structural roots
separately.

At construction, find the largest selected bit index D across both tables.
Store `B = floor(D / 8) + 1`, or zero if there are no stack roots. Every
row has that width. The scanner reads B directly without computing the
frame size or inspecting other rows. Validate whole-cell alignment, slot
ownership, frame bounds, allowed GPRs and size arithmetic at construction.

For polls, bit r names the saved cell for architectural register `xr`.
This mask selects tagged cells from the stub's save image. The stub also
preserves live untagged registers. A call row has no register field and
the builder rejects any nonzero call mask.

For key width K the payload costs `12 + (C + P) * (K + B) + 4 * P` bytes.
For example, with two-byte keys and two-byte bitmaps, 20 calls and two
polls take 108 bytes, excluding the vector object and allocator
overhead. Storing a mask for every stop would add 80 bytes. A single
wide, sparse frame can make B expensive. Measure the distribution of
bitmap widths before adding compression or a second encoding.

Binary-search the exact continuation key in the appropriate sorted
array. A call at index j uses stack row j. A poll at index j uses stack
row C + j and mask j.

For example, a call with its only root at FP − 96 selects bit 11.
If this is the deepest root, B is 2 and the call row is `00 08`.
A poll with roots only in `x0` and `x2` has row `00 00` and mask
`0x00000005`. An unboxed double at FP − 104 leaves bit 12 clear.
