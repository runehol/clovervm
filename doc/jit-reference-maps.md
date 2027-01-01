# Precise reference maps for compiled frames

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Partial |
| Scope | Writable roots at explicit compiled polls and in callers suspended at collecting calls |
| Owning layers | Lowering assigns map IDs. Allocation publication selects roots. Materialization resolves locations. AArch64 binds continuations. Each JIT code object owns its table. |
| Validated against | `308bad6e` (2026-12-27) |
| Supersedes | N/A |

**Implemented through publication.** The compiler builds precise maps for
explicit polls and collecting calls through Machine IR. The AArch64 backend
can bind a map to a return address and publish the table with the code.
The emitter still rejects instructions that can enter a safepoint, so
production tables are empty. [Executable integration](#executable-integration)
describes how a stopped frame would expose its roots to the collector.

A reference map lists the **writable cells the collector must repair**
at one compiled stop. If a value moves, the next instruction that uses
it must read the repaired copy. A stale copy in a dead location is harmless.

| Stop | State to preserve | Possible map entries |
|---|---|---|
| Active poll | The current frame resumes at the poll continuation | Tagged spills, incoming parameters, staged outgoing arguments and saved GPRs |
| Suspended call | The caller resumes after the callee returns | Tagged spills and incoming parameters |

The [caller code cell](#protecting-the-frame-header) is a structural root
that the frame walker visits separately. [Side exits](jit-side-exit-lowering.md) reconstruct Python
state. A reference map needs no variable names, interpreter destinations
or boxing recipes. A value needed only by a later side exit still counts
as live. The [bytecode translator](../src/jit/core_bytecode_translator.cpp)
replaces dead temporaries in snapshots with `Uninitialized`, so recovery
does not keep their former values live. The [transition executor](jit-transition-program.md) runs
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

## Compiler pipeline

The pipeline accepts constructed Core graphs with explicit polls and
fully adapted calls. The Machine IR dump shows the transfers, map ID
and writable locations at each stop. The [integration tests](../tests/test_aarch64_execution.cpp)
exercise this path without executing the stops.

| Stage | Responsibility |
|---|---|
| [Core to MachineSSA](#core-to-machinessa-lowering) | Assigns each stop an ID and an empty map in the CFG. |
| [AArch64 constraints](#aarch64-allocation-constraints) | Fixes argument and result locations and reserves clobbered cells. |
| [Allocation](#constructing-maps) | Records stop positions, assigns locations and populates maps during publication. |
| [Materialization](#materializing-machine-ir) | Emits transfers and projects each map to registers and FP-relative offsets. |
| [Verification](#compiler-verification) | Checks the graph and the locations allowed at each stop. |
| [Emission](#registering-continuations) | Resolves labels after relaxation and builds the PC table before cache publication. |
| [Publication](#storage-and-lifetime) | Transfers the table from `PublishedCode` to `JitCodeObject`. |

The [binding tests](../tests/test_jit_reference_map_table.cpp) use explicit
assembler calls to exercise PC binding and lookup independently of instruction support.
The [code object tests](../tests/test_jit_code_object.cpp) check ownership
across collection.

## Reference maps in the IR

Core instructions describe what can happen during execution. None carries a
map. Core-to-MachineSSA lowering gives each potential stop a
graph-local `ReferenceMapId` attribute. [`instruction.def`](../src/jit/instruction.def)
defines the same mapped variants for MachineSSA and Machine.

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

[`Instruction::may_enter_safepoint()`](../src/jit/instruction.h) tests
`EffectProfile::MayEnterSafepoint` in the instruction's possible effects.
Execution can reach a safepoint directly or through a callee. A poll can
take the fast path, so the effect is optional. `has_reference_map()`
independently checks for the `reference_map_id` attribute in the layout.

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

Core has [two managed call families](../src/jit/instruction.def).
Their arguments are already adapted to the target's parameter order.
Production bytecode translation does not yet perform the
[specialization](#specialization-before-core) required to construct them.

The `compiled_target` attribute holds a resolved
[`JitCodeObject *`](../src/jit/jit_code_object.h). The heap-object attribute
pool borrows the target. Its owner must keep it alive throughout compilation.
The printer gives each distinct target a graph-local name such as `jit0`.
Lowering preserves this attribute. Neither the `Function` nor the callee's
`CodeObject` is a call operand. The target identifies the compiled entry and frame
layout without imposing a register constraint. Both forms retain
the tagged result and `interpreter_return_pc_offset` attribute. The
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

Dedicated instructions handle unboxed values. [AArch64](../src/jit/aarch64_cfg_emitter.cpp)
emits a direct payload load for `UnboxF64`. The [VM stub](../src/jit/aarch64_stubs.cpp)
for `BoxF64` takes a double in `d0`, returns a tagged value in `x0` and
preserves the other allocatable registers. Neither operation needs a
general native signature descriptor.

None of these calls takes a snapshot for GC. Each side exit owns its
recovery state independently of the reference map.
If an exception requires reconstruction of a suspended caller, exception
lowering must provide that recovery state separately. A reference map
cannot supply it, and recovery must never replay a committed call.

### Representation and ownership

A `ReferenceMap` is a first-class IR data structure. Each entry describes
one writable cell containing a live tagged value. Allocation publishes
[`PhysicalLocation`](../src/jit/physical_location.h) entries with explicit
stack areas. Machine IR uses [`ResolvedLocation`](../src/jit/resolved_location.h)
entries with FP-relative byte offsets.

```cpp
struct UnresolvedReferenceMap
{
    std::vector<PhysicalLocation> locations;
};

struct ReferenceMap
{
    std::vector<ResolvedLocation> locations;
};

using ReferenceMapId = DenseId<ReferenceMap>;
```

Each [`ControlFlowGraph`](../src/jit/control_flow_graph.h) at MachineSSA or
Machine level owns its own `std::vector<ReferenceMap>`. An instruction
stores only the index. Family metadata locates the attribute in inline
or indirect storage. The expression
`graph.reference_map(instruction.reference_map_id())` returns a read-only
span of locations. The opcode gives the stop kind. Machine IR contains
no machine PC.

| IR level | Instruction | CFG array |
|---|---|---|
| Core | No map ID | No maps |
| MachineSSA | Mapped variants carry an ID | Empty map at every allocated index |
| Machine | Same immutable instruction and ID | Resolved locations for each surviving stop |

**ID allocation.** Only a [builder](../src/jit/graph_builder.h) created with
`GraphBuilder::machine_ssa(session)` can call `emplace_reference_map()`.
It appends an empty map and returns its index. During a rewrite,
[`RewriteContext::emplace_reference_map()`](../src/jit/graph_rewriter.h)
requires a MachineSSA target, including during Core lowering. The context
starts its count at the graph's map count. Each allocation returns the
current count as an ID and increments the staged count. The builder and
rewriter share the [ID capacity check](../src/jit/reference_map.h).

The rewriter appends empty entries at commit. A no-op rewrite discards
its staged IDs and leaves the graph's mutation generation unchanged.

**MachineSSA rewrites.** In-place rewrites preserve the existing array.
Retained instructions keep their IDs. [Instruction reconstruction](../src/jit/instruction_reconstruction.h)
copies the ID even in `AlwaysClone` mode. When both the original and a
second stop survive, the transformation constructs the additional
stop with a fresh ID from `context.emplace_reference_map()`.
Removing a stop leaves its entry unused. IDs remain stable. For example,
if a rewrite removes stop #1 from a graph with #0, #1 and #2, the next
stop gets #3. The array has four entries and three owners.

A live stop with zero roots has an empty map. An unused Machine entry
may still contain locations. The printer follows surviving instructions,
so unused entries never appear in the dump.

### Core to MachineSSA lowering

After Core optimization, the backend calls `lower_to_machine_ssa(session, graph)`.
This target-independent pass owns the decision about which instructions
to sink, side-exit planning and the transition to MachineSSA. Its caller
supplies only the session and the optimized Core graph.

The [pass](../src/jit/machine_ssa_lowering.cpp) runs
`select_side_exit_sunk_instructions(graph)` and [plans side exits](jit-side-exit-lowering.md#lowering-boundary)
against the original instruction IDs and uses. One [graph rewrite](../src/jit/graph_rewriter.cpp)
removes sunk definitions from executable order and lowers their owners.
It replaces polls and collecting calls with their `WithRefMap` variants,
allocating an empty map for each stop. Instructions legal at both levels
keep their form, including `NoSafepointCall` and any `BoxF64` on the main path.

The rewrite uses original callback inputs so plans still match their
owners. It redirects uses of replaced definitions, including edge and
recovery arguments, and commits the graph and map entries together.

## AArch64 allocation constraints

A poll has no operands, results, temporaries or clobbers. It stays in
its original instruction order during lowering.
A collecting call consumes its arguments Early and defines its result
Late. It clobbers the full [outgoing argument area](#outgoing-argument-locations)
at Late.

A tagged Late use or Early definition could cover `[E,N)` without
surviving a call. The mapped call constraints avoid both cases.
A pre-call guard carries its own recovery uses on a separate instruction.

Each mapped call reserves all allocatable registers at Late.
The fixed Late result reserves its own register, so the clobber set
omits it to avoid a [constraint collision](../src/jit/allocation_constraints.cpp).
The [platform call clobbers](../src/jit/aarch64_allocation_constraints.cpp)
used by current non-collecting helpers leave preserved registers available
and are insufficient for mapped calls. A tagged register surviving a
collecting call is an allocation error.

### Managed calls

The first eight adapted arguments occupy `x0` through `x7`. Each
subsequent argument `i` (zero-based) uses `OutgoingCallArgument(8 * (i - 8))`.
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
| `x0` before the call | Implicit `ThreadState *` from `x25`. No SSA operand or allocator use. |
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

[StackLocationKind](../src/jit/physical_location.h) identifies the storage
area. `FrameHeader` is reserved for header fields. Locals and temporaries
that need stack storage use spill slots.

| Area | AArch64 byte displacement | First cell |
|---|---|---|
| `FrameHeader` | From FP, increasing | `FrameHeader(0)` |
| `IncomingParameter` | From FP, above the four-word header | `IncomingParameter(32)` |
| `SpillSlot` | From FP, growing down | `SpillSlot(-8)` for an eight-byte spill |
| `OutgoingCallArgument` | From the managed call-time SP, increasing | `OutgoingCallArgument(0)` |

Within one frame, the area and signed byte displacement identify a cell.
Different areas are disjoint. Within an area, allocation, occupancy,
transfer resolution and the Lean model compare offsets for identity
and byte ranges for overlap. For example,
`FrameHeader(0)` and `OutgoingCallArgument(0)` have different bases.

Across a managed call, the caller's `OutgoingCallArgument(0)` and the
callee's `IncomingParameter(32)` deliberately name the same address.
The callee's FP is 32 bytes below the caller's call-time SP.

### Incoming parameters

Both polls and suspended calls support live tagged
`IncomingParameter` and `SpillSlot` cells. For managed argument `i >= 8`,
the callee uses `IncomingParameter(32 + 8 * (i - 8))`.
Only live parameter cells qualify. Padding and stale argument homes
contribute no roots. The interpreter entry path still limits compiled
entry to eight arguments.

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
  the value before the call, including on an incoming edge. The transfer
  schedule retains the area until materialization projects the address.
- AArch64 computes the maximum stacked argument count across the graph.
  Every mapped call clobbers that many eight-byte cells Late, even if
  the call itself takes no stacked arguments. Neither native form
  passes stack arguments. Only the collecting form clobbers this area.
- A poll preserves the entire area. If a tagged argument is staged before
  the poll and remains live there, its cell belongs in the poll map.
  The subsequent call reads the relocated value from that cell Early.
  Its Late clobber keeps the cell out of the suspended caller's map.

The backend lists register and stack clobbers together in instruction
constraints. The [scanner](../src/jit/regalloc/live_range_scanner.cpp)
creates one Late definition per entry.
Both the [C++ validator](../src/jit/regalloc/problem.cpp)
and [Lean model](../proofs/jit/CloverJIT/Allocation/Problem.lean) require
each clobber to have a fixed location and no uses.

### Resolving stack locations

The [allocator](../src/jit/regalloc/spill_region.h) assigns spills signed
FP-relative offsets. Header fields and incoming parameters also use FP.
Suspended call maps contain only FP-relative stack cells. Poll maps can
also name staged outgoing arguments relative to the managed call-time SP.
Materialization projects explicit loads, stores and reference maps to
FP-relative byte offsets. [`EffectiveAssignments`](../src/jit/emission_assignments.h)
projects each occurrence when queried.

Only `OutgoingCallArgument` needs late resolution.
[`FrameLayout::project`](../src/jit/frame_layout.cpp) implements the
[reserved call frame convention](aarch64-jit-calling-convention.md#planned-compiled-argument-window).
For spill bytes S and aligned outgoing bytes A, the FP-relative
displacement of `OutgoingCallArgument(d)` is `-align_up(S, 16) - A + d`.

For example, with 48 spill bytes and 32 reserved outgoing bytes,
`OutgoingCallArgument(8)` resolves to FP − 72. `SpillSlot(-8)` stays at
FP − 8 regardless of either extent. Include alignment and outgoing space
in capacity checks before any argument store can execute. Keep the spill
extent separate from that reservation.

An outgoing cell can also be a source for interpreter recovery. A
[guard's recovery operands](../src/jit/aarch64_allocation_constraints.cpp)
accept `AnyLocation`, so a value staged for a later call can already
occupy an outgoing cell when the guard fails. The [side-exit binding
builder](../src/jit/aarch64_transition.cpp) queries the resolved input and
converts its FP-relative byte displacement to a signed slot index. With
a 16-byte reservation, outgoing offset zero binds to slot −2.

The [Lean storage law](../proofs/jit/CloverJIT/Allocation/Feasibility.lean)
requires equal-width accesses to the same stack location (area and byte
offset) to identify the same storage. The [frame layout laws](../proofs/jit/CloverJIT/Allocation/FrameLayout.lean)
preserve spill identity across typed accesses and require spills to be
disjoint from fixed cells used by the scan.

## Constructing maps

The value representation determines the allocation type. Liveness
includes uses on the execution path and in later recovery. Only `GPR64Tagged` slices
contribute roots. Unboxed integers, doubles and non-GC pointers need no
repair. A raw movable heap pointer or derived address must be recomputed
from a repaired base if needed after a stop.

Merging ranges and connecting block edges require equal allocation
types. A slice inherits its bundle's type. `GPR64Raw` and `GPR64Tagged`
can reuse the same register or spill at disjoint times.

### Site recording during live-range scanning

The [scanner](../src/jit/regalloc/live_range_scanner.cpp) visits
each instruction in [position order](../src/jit/regalloc/numbering.h).
`scan_instruction` records the Early position and ID of each stop,
including a poll with no operand occurrences.

```cpp
struct ReferenceMapSite
{
    Position position;
    ReferenceMapId id;
};
```

The scanner checks each ID against the source graph's map count before
recording the [site](../src/jit/regalloc/reference_map_site.h), even if
the poll has no roots. Publication asserts this precondition in Debug.

[`ScanResult`](../src/jit/regalloc/live_range_scanner.h) owns the site
vector. The [register allocator driver](../src/jit/regalloc/allocator.cpp)
keeps it alongside the packed problem until publication. Packing, splitting
and placement never consult it. The vector is already sorted by position. A
rewrite can reorder or remove stops, so neither the ID order nor the array
size tells us which stops a slice covers.

### Root selection during publication

The [register allocator driver](../src/jit/regalloc/allocator.cpp) passes
the original graph and a borrowed span of sites to
[`publish`](../src/jit/regalloc/publication.cpp). It sizes the reference
map vector in [`RegisterAllocation`](../src/jit/regalloc/publication.h)
once to match the graph's map count, including unused indices.
`publish_slices` fills the maps alongside the occurrence locations and
transfers. [Graph-free fixtures](../tests/allocation_differential/main.cpp)
call it directly and omit the optional sites and maps.

For each active slice in the [completed result](../src/jit/regalloc/assignment.h),
publication reads its assigned physical location before visiting its
occurrences. It applies this rule to the whole slice.

```text
if sites is nonempty and bundle.type == GPR64Tagged and location outside FrameHeader:
    for each clipped interval [start, stop) in slice.coverage:
        site = first site with position >= start
        while site exists and late(site.position) < stop:
            record location in result.reference_maps[site.id]
            advance site
```

`publish_roots` clips each [interval](../src/jit/regalloc/coverage.h)
to the slice and binary-searches the sites for its start. This handles
gaps and touching definitions, even on slices with no occurrences.
There is no extra traversal of the graph or the assigned slices.

The map stores each live tagged location by value. Entry order has no
significance. Publication skips the frame header because the
[frame walker](../src/memory/managed_frame_roots.h) visits the tagged
caller code cell at `FrameHeader(16)` independently of SSA liveness.
The other header words are raw. A live copy of the caller code in a
spill or a poll register still needs its own entry.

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
RegisterStoreStack     [fp - 8] <- x3
ManagedCallWithRefMap  #0  { [fp - 8] }
RegisterLoadStack      x5 <- [fp - 8]
... last use of x5 ...
PollWithRefMap         #3  {}
```

## Materializing Machine IR

### Machine graph ownership

[`RegisterAllocation`](../src/jit/regalloc/publication.h) owns the unresolved
maps and frame layout. The [materializer](../src/jit/cfg_materializer.cpp)
projects the array in index order, preserving empty and unused entries
and the order of roots within each map. It passes the resolved maps to
`GraphBuilder::machine`. The
[builder](../src/jit/graph_builder.cpp) owns the populated maps before
it adds the original mapped instructions and publishes the graph.
The original MachineSSA graph keeps its empty maps.

The [materializer](../src/jit/cfg_materializer.h) emits the entire
parallel move sequence before the stop. Stores and map entries use the
same FP-relative offsets. Scratch registers used to break cycles never enter a map.

[`RegisterAllocatedCFG`](../src/jit/emission_assignments.h) refers to the
published Machine graph. The [backend](../src/jit/aarch64_backend.cpp)
borrows the maps from that graph. No allocator positions or references
to slice storage escape into Machine IR.

MachineSSA prints `poll_with_ref_map {reference_map_id = rm0}`.
Machine adds the assigned locations, for example
`poll_with_ref_map {reference_map_id = rm0 [x3, [fp - 8]]}`.
An empty Machine map prints `rm0 []`. A Machine peephole rewrite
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

Allocator-generated copies may read the frame header.
[`MaterializedBlockBuilder::emit_copies`](../src/jit/cfg_materializer.cpp)
checks the area of each `StoreStack` destination before projecting it
into a `RegisterStoreStack` operand. A `FrameHeader` destination is fatal in both
Debug and Release.

The check runs after transfer composition and parallel move resolution.
An identity transfer that disappears needs no check. Explicit frame setup
and [link-register preservation](../src/jit/aarch64_cfg_emitter.cpp)
use separate operations outside this copy path.

## Shared AArch64 lowering entry point

Production and tests share the [AArch64 lowering entry point](../src/jit/aarch64_backend.h).

```cpp
[[nodiscard]] Result<RegisterAllocatedCFG, AArch64CompilationError>
lower_to_aarch64_machine_ir(CompilationSession &session,
                            ControlFlowGraph &graph,
                            const JitCompilerOptions &options);
```

The [backend](../src/jit/aarch64_backend.cpp) lowers the optimized Core
graph in place and notifies
`on_machine_ssa_ir`. It builds constraints and calls
`regalloc::allocate_and_materialize`. The [allocation driver](../src/jit/regalloc/allocator.cpp)
combines the incoming and outgoing stack counts from the constraints with
the assigned spill extent. It publishes the resulting `FrameLayout` and
passes it to `EffectiveAssignments` in the allocated CFG.

The backend notifies `on_machine_ir` with the Machine graph and effective
assignments before returning the allocated CFG. The compilation session
owns the graphs. This path needs no code cache or runtime targets.

The production wrapper `compile_to_aarch64` obtains the VM stubs, calls
the shared lowering entry point and supplies the side-exit thunk and
`BoxF64` stub to [emission](../src/jit/aarch64_cfg_emitter.cpp).
The backend returns [`PublishedCode`](../src/jit/code_cache.h) with the
frame layout and reference map table. After notifying the machine code
observer, the [compiler](../src/jit/jit_compiler.cpp) calls
`take_reference_maps()` to move the table into the
[`JitCodeObject`](../src/jit/jit_code_object.h) alongside the code and layout.

### Failure handling

Unsupported input returns a compilation error so execution can fall
back to the interpreter. A native call with eight explicit arguments
fails constraint construction with `UnsupportedNativeCallArity`. Emitter
preflight rejects mapped instructions with
`JitCodeError::UnsupportedInstruction` in both Debug and Release.

A broken compiler invariant is fatal. The scanner checks each site's
ID before publication can index the array, even for a stop with no
roots. The materializer enforces the frame-header write prohibition.
Neither check depends on Debug verification.

## Compiler verification

The [CFG verifier](../src/jit/cfg_verifier.cpp) checks that each
MachineSSA or Machine instruction carries an ID exactly when it has
`MayEnterSafepoint`. Each owner has a unique, in-range ID. Reachable
side-exit regions cannot contain safepoints. MachineSSA maps are empty.

Before projection, the verifier rejects frame header roots at every stop
and outgoing argument cells at calls. Both kinds of stop admit spills and incoming
parameters. Polls also admit outgoing argument cells. After projection,
the Machine verifier rejects duplicate locations in each owned map and
allows register roots only for GPRs at polls. Unused Machine entries
require no location checks. These structural checks cannot establish
that a map contains every live root.

[Scanner tests](../tests/test_jit_allocation_scanner.cpp) and
[publication tests](../tests/test_jit_allocation_publication.cpp)
exercise the position and interval rules. The [AArch64 integration tests](../tests/test_aarch64_execution.cpp)
compare maps with the transfers and assignments visible in Machine IR.
`ManagedCallArgumentStagedBeforePoll` checks that a staged outgoing
argument appears at the poll and disappears at the call.
`ManagedCallsAndNativeCallsPrintTheirMachineRoots` exercises multiple
call families and side-exit printing in the same graph.

The [Lean model](../proofs/jit/README.md) and the
[allocator](../tests/allocation_differential) and
[materializer](../tests/materializer_differential) differential suites
cover storage identity, clobbers and transfers. They do not prove map
completeness or exercise collector relocation.

## AArch64 reference map table

The [runtime lookup proposal](jit-reference-map-lookup.md) uses this
format for both static adapters and compiled code.

Each [`JitCodeObject`](../src/jit/jit_code_object.h) owns one
[`ReferenceMapTable`](../src/runtime/reference_map_table.h). Both `PublishedCode`
and `JitCodeObject` expose the table by const reference through
`reference_maps()`. A sorted index maps absolute return PCs to self-contained
records in an array of 32-bit words. Moving code requires rebinding
the absolute PCs.

### Registering continuations

Each [emission attempt](../src/jit/aarch64_cfg_emitter.cpp) owns a fresh
`ReferenceMapBindings`. Calling `bind(assembler, id)` immediately after a
linking instruction records a label at its continuation and the Machine
graph's map ID. A retry with far addressing discards the first attempt's
labels. Both attempts read the same immutable graph.

After [machine code finalization](../src/jit/machine_code_emitter.h),
`ReferenceMapBindings::finalize` adds each label's final byte offset to
the executable base once. For example, a direct `bl` at `0x1000` writes
`0x1004` to LR. If the call expands to four address-building instructions
and a `blr`, LR contains `0x1014`. The table stores the exact address in
LR, so lookup needs no adjustment.

Each binding produces one entry, even for an empty map. An unused map ID
produces none. The [binding test](../tests/test_jit_reference_map_table.cpp)
forces a retry and checks three continuations at byte offsets 4, 24 and 28.

### Entry format

The [table](../src/runtime/reference_map_table.h) stores 16-byte index entries
sorted by absolute PC. The ID and opcode stay in the compiler.

| Field | Storage | Meaning |
|---|---|---|
| `pc` | `MachineAddress` | Exact return address |
| `map` | `const uint32_t *` | Pointer to the record's header in the table's fixed array |

`lookup(return_pc)` uses binary search and returns a borrowed pointer to
the header or `nullptr` if the exact PC is absent. A map with no roots
still has a header. The stack walker must treat a miss at a known
safepoint as fatal. Given a non-null pointer, `decode_reference_map`
returns a `ReferenceMapView` with the highest slot,
a register mask and a borrowed span of bitmap words.

### Payload and scanning

Header bits 0–15 encode the signed highest slot. Bits 16–30 count stack
bitmap words. Bit 31 indicates that a GPR mask follows the header.
Bit r of the mask selects the writable save cell for `xr`. Only polls can
have register roots. An absent mask decodes to zero.

The [materializer resolves outgoing arguments](#resolving-stack-locations)
before encoding. One contiguous bitmap covers incoming parameters,
spills and staged outgoing arguments. Stack bit i selects
`fp[highest_slot - i]`, with the subtraction performed in signed
arithmetic. Bit i is bit `i % 32` of word `i / 32`, counting from the
least significant bit. Header slots, holes, padding and unused high
bits stay clear. The scanner needs no frame size or stack area tags.

For example, a poll with roots in `x2`, `fp[4]` and `fp[-1]` has three
words. The header is `0x80010004`, the mask is `0x00000004` and the bitmap
is `0x00000021`. Stack bits 0 and 5 select the incoming parameter and
spill. A call with the same stack roots stores `0x00010004` followed by
`0x00000021`.

With no stack roots the length and highest slot are zero. A register-only
poll consumes a header and a mask. An empty map occupies one zero word.

### Storage and lifetime

Given a continuation PC and a Machine map,
[`add_aarch64_reference_map`](../src/jit/aarch64_cfg_emitter.cpp) converts
aligned FP-relative byte offsets to signed eight-byte slot indices and
GPR numbers to mask bits. The [table builder](../src/runtime/reference_map_table.cpp)
returns `ReferenceMapError::TooLarge` before appending a record if the
highest slot, bitmap length or total word count exceeds the format limits.
The emitter translates this to `JitCodeError::ReferenceMapTooLarge`.
While the word vector can grow, the builder tracks each record by its
word offset.

Finalization sorts the pending entries and rejects duplicate PCs. It copies
the words once into a single fixed array and resolves each offset to a
header pointer. An empty table needs no allocation. The builder can then
be reused independently.

The move-only table owns the array through `std::unique_ptr<const uint32_t[]>`.
Moving it into the stable code object preserves every header address.
The [existing destruction hook](../src/jit/jit_code_object.cpp) runs
its C++ destructor, releasing the index and array. Neither buffer contains
managed references. The lookup view borrows the table while its owner
is rooted. The mask and bitmap describe writable roots elsewhere and
remain unchanged during collection.

## Executable integration

**Proposed runtime protocol.** The table and its lookup API are available.
The [managed frame walker](../src/memory/managed_frame_roots.h) currently
treats every active frame as interpreted. Executable stops still need
instruction emission, publication of the stopped frame, root scanning
and resumption from the repaired cells.

The first target is [one executable poll](#first-executable-poll) in a
compiled frame entered from the interpreter. Direct managed calls,
fused closure entry and native reentry are separate extensions.

### Finding a map from a stopped frame

On the dual-stack VM, the tagged owner identifies the execution mode.
The top frame gets its owner from the published state. For each older
frame, the **younger managed frame** supplies the caller's owner in the
[header](../src/bytecode/code_object.h) at FP + 16. This is an ordinary
tagged `Value` slot. Its native layout selects the scan.

| Owner layout | How to scan that activation |
|---|---|
| `NativeLayoutId::CodeObject` | Use the interpreter's parameter, local, temporary and continuation layout. |
| `NativeLayoutId::JitCodeObject` | Look up the exact machine continuation in this compiled version's reference map table. |

The saved owner roots the executing version even if the same bytecode
has another compiled version. Interpreter recovery also needs a traced
link from that version to its bytecode owner. Neither scanning nor
unwinding needs a global PC registry to discover the owner.

Only committed managed frames have this header. Native stack words
must never be interpreted as managed headers.

### Continuation placement

Both types of stop use the same [binding mechanism](#registering-continuations).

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

### Walking the table

1. At an active poll, the stub publishes the managed FP, rooted
   `JitCodeObject`, incoming LR and writable register image. It saves
   allocated registers before using them as scratch. In particular,
   `x24` can contain a live value.
2. For a compiled activation, binary-search its table for the exact
   continuation. A miss is a broken VM invariant. Even a stop with no
   roots has an entry. The subtraction of one byte used by
   [interpreter exception dispatch](../src/runtime/interpreter.cpp)
   for protected ranges does not apply.
3. Visit the selected stack cells and any selected saved GPR cells
   through their writable addresses. Resume from the repaired storage.
   Lookup and scanning allocate nothing and invoke no managed code.
4. Visit the structural caller owner at FP + 16 once, then follow the
   previous FP. Stop at the sentinel. Otherwise dispatch on the repaired
   owner's layout. A compiled caller uses the saved PC at FP + 8.
   FP + 24 is the separate interpreter continuation.

### First executable poll

The [existing visibility invariant](jit-register-allocation.md#frame-visibility-at-safepoints)
keeps raw spills invisible to GC until the frame returns or completes
recovery. A continuing poll changes that invariant. The first executable
test must collect inside a loop and resume in the same compiled activation
with a relocated object.

1. **Emit the poll.** Insert `Poll` in the
   [translator](../src/jit/core_bytecode_translator.cpp) at `LoopJump`,
   `LoopJumpIfTrue` and `LoopJumpIfFalse`, before guard or branch lowering.
   Loop depth alone cannot identify these sites. Cover both outcomes of
   conditional jumps. Extend the [frame decision](../src/jit/aarch64_cfg_emitter.cpp)
   to treat `PollWithRefMap` as a potential call. Emit the slow call
   and bind its continuation before branching back to the fast path.
   Preserve allocatable registers and outgoing slots. Keep executable
   polling disabled until the runtime can scan and resume the frame.
2. **Publish a compiled stop.** Give
   [`PublishedFrameState`](../src/runtime/thread_state.h) an explicit
   compiled alternative with managed FP, rooted owner, machine continuation
   and a borrowed writable save image. The current
   [publication path](../src/runtime/thread_state.cpp) validates bytecode
   PCs and derives the frame low address from interpreter slots. A compiled
   stop uses its own PC validation and compiled frame extent. The
   managed stack must accommodate the larger of the compiled reservation
   and interpreter recovery space.
   Keep the save image stable until the runtime withdraws the record,
   before restoring registers or releasing the stub frame. A nested entry
   must preserve the outer publication.
3. **Walk and resume.** The [frame visitor](../src/memory/managed_frame_roots.h)
   scans mapped spills and incoming parameters. At a poll it also scans
   mapped outgoing cells and saved GPRs.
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

Exercise a conditional loop with a request raised during compiled
execution. Make both the taken and fall-through cases consume relocated values. Check
that a subsequent side exit reconstructs those values, and that the
thread no longer publishes the stub's save image after resumption. A
test that only checks the final Python result can pass by falling back
to the interpreter without ever exercising a compiled stop.

## Proposed executable calls and transitions

### Specialization before Core

The proposed specialization uses the Python call's inline cache before
producing a managed Core call. A general `PythonCall` belongs above Core.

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
[Frame elision](#possible-frame-elision) is a separate proposal.
A needs its own tagged `JitCodeObject` for the header. A traced pool
slot initialized before publication is one possible source. Header
setup introduces no additional SSA operands.

| Byte offset from B's FP | Contents |
|---|---|
| +0 | A's managed FP |
| +8 | A's compiled continuation immediately after the call |
| +16 | A's tagged `JitCodeObject`, a structural root |
| +24 | A's interpreter continuation from `interpreter_return_pc_offset` |

The interpreter continuation at +24 is the [encoded bytecode pointer](../src/runtime/interpreter.cpp)
computed from the offset. The compiled continuation at +8 must match
the label used for A's reference map. The call also produces that
address in `x30`. Coordinate
the header store with [link-register preservation](../src/jit/aarch64_cfg_emitter.cpp)
when implementing emission. The walker must see a complete header before
B can safepoint.

A branches to B's resolved entry. Publication must retain a traced
dependency on B's executable owner for as long as the direct call can
run. An embedded address alone does not keep the target alive. At a poll
B publishes its own owner independently of the caller information in its
header.

### Fused closure entry

One option combines entry and closure setup in a second bytecode,
provisionally named `EnterWithFreeVars`. In this design it replaces
standalone `CopyFreeVars`. Plain `Enter` handles functions without free
variables, including functions that only create cells for their own
locals. The [current function prologue](../src/compiler/codegen.cpp)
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

The interpreter and compiled entry must agree on the closure input.
Update the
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

**Mixed frames.** Each managed header describes its caller. A side exit
that reconstructs the youngest frame for the interpreter preserves the
compiled caller's tagged owner and original machine continuation.
The dual-stack walker follows managed links across native transitions.
A unified stack needs a separate way to recognize native boundaries
before inspecting a header, such as distinguished adapter returns.

## Runtime verification requirements

- Emit one key for a live empty map and none for a removed stop. Cover
  the case where every stop has been removed.
- Exercise emitted poll slow paths after a near-to-far retry. Two polls
  calling the same stub must select their own entries.
- Stage an argument in `OutgoingCallArgument(0)` before a guard that
  captures it for recovery. Force the side exit before the call and
  verify the interpreter receives the staged value. With 48 spill bytes
  and 32 outgoing bytes, the binding must read FP − 80. FP + 0 holds
  the previous frame pointer.
- Force collection at every executable poll. Exercise joins, backedge
  swaps, spill reloads, staged outgoing arguments and side-exit recovery.
  Verify that objects actually move, subsequent reads observe the relocated
  values and live untagged values survive unchanged.
- Force relocation with an active poll above suspended callers and across
  native reentry. Check normal return, exceptional return and a later side
  exit. Exercise both short and expanded call encodings and an empty map.
- Scan empty, register-only, stack-only and mixed maps. Cross the word
  boundary at bits 31 and 32 and leave frame header gaps untouched.
- Walk alternating interpreted and compiled frames, including two versions
  of one bytecode owner. Verify that the suspended version remains rooted
  and supplies its own table.

## Possible frame elision

Keep the [four-word header](#caller-owned-frame-setup) as the baseline.
Machine IR needs neither a global registry nor a change
to frame setup. A promising later direction is to let the callee decide
whether to establish a frame and recover caller state from the saved
return PC on demand.

For a direct compiled call from A to B, the return PC lies in A. A
code-range index could identify the exact executing version of A and
its bytecode owner. Within that version, the same exact continuation key
could select both A's reference map and the interpreter continuation
offset for the call. GC needs the map. Recovery and unwinding can also
use the owner and offset. An ordinary compiled return needs no lookup.

A possible registry maps executable ranges to exact `JitCodeObject`
versions. A mutex can protect publication, retirement and lookup if
threads cannot park at a safepoint while holding it. The owner still
needs a lifetime guarantee after unlocking. The extra lookup and lock
on each unwind step are costs to evaluate before removing the owner slot.

This could reduce a compiled frame record to the previous FP and return
address. A leaf could omit even that record if every stop and exit can
still recover the required state. Before adopting this convention,
specify how to keep code and its bytecode owner alive during lookup,
walk a frameless activation, recognize adapter returns outside compiled
code and establish the interpreter's full frame on recovery.
