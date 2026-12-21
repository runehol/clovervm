# JIT Register Allocation Materialization

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | The Lean algorithm and proofs, C++ materializer and AArch64 backend integration are complete. |
| Scope | Lowering allocated blocks and assembling the emission CFG from lowered arms |
| Owning layers | Allocation supplies transfers and occurrence assignments. Materialization lowers transfers. Projection builds helpers and binds scratch registers. The emitter looks up original operands and chooses layout. |
| Validated against | [Proof audit, differential comparisons and integration tests](#verification-record) |
| Supersedes | [Allocation materialization script](jit-allocation-materialization-script.md) and the post-allocation rewrite in [JIT register allocation](jit-register-allocation.md) |

## Production path

The [AArch64 backend](../src/jit/aarch64_backend.cpp) uses one path for every
compilation. A split changes where an operand is read. It does not require
a new SSA definition for each move.

![AArch64 JIT data flow. The transfer schedule feeds the Machine CFG builder. Occurrence assignments reach emission through the rebuilt branch ID overlay.](jit-register-allocation-materialization.svg)

The dashed path carries operand locations directly to emission.
The materializer reads the schedule, original graph and target scratch
pairs. [`AllocationAndCFG`](../src/jit/aarch64_backend.h) keeps the
publication and rebuilt graph's ID overlay alive while
`EffectiveAssignments` borrows the two lookup tables. The backend pairs
the published code with the spill extent from `PublishedAllocation`.

For example, a call can pass one value twice. The [Machine dump](../tests/test_jit_ir_print.cpp)
shows the same definition in two argument registers and the call result
reusing the input definition's register.

```text
bb0(%0@x0):
  x1 = mov x0
  x2 = mov x0
  %1@x0 = trusted_handler_call [%0@x1, %0@x2] {handler = <trusted_handler>}
  bare_return %1@x0
```

The copies name registers directly. The call retains both references to
`%0`. Its operand indices distinguish the two [occurrence assignments](#occurrence-assignments).
The emitter consumes the rebuilt graph immediately after observation.

## Materialization contract

Allocation publishes two views of the same `MachineSSA` CFG. Materialization
reads only the **transfer schedule**. Emission uses **occurrence assignments**
to locate original inputs, results and temporaries.

The [Lean proofs](../proofs/jit/README.md) start at a well-formed schedule.
They establish its effect for **any incoming contents**, even if allocation
overwrites a needed value. Whether the assignments and schedule implement
SSA dataflow, instruction timing and recovery is a separate allocator
obligation. The proof does not interpret AArch64 instructions or prove
the C++ implementation.

| Stage | Lean operation | What must be preserved |
|---|---|---|
| [Placement](#transfer-placement) | `schedule b` | Every phase in execution order at each instruction and arm |
| [Lowering](#lowering-transfers) | `Block.map lower` | Instructions, targets and transfer effects. Only scratch locations may be introduced. |
| [Assembly](#assembling-outgoing-arms) | `assembleBlock` | Each arm's copies and original target, via at most one helper |

In the [Lean model](../proofs/jit/README.md), a `MaterializedBlock` still carries copies
on edges. C++ publishes
[`IRLevel::Machine`](#assembling-the-emission-cfg) **after assembly**,
with helpers and concrete locations. [Differential tests](#differential-tests-for-the-materializer)
compare the two implementations at that boundary.

The proof starts with [one transfer sequence](#transfer-model), lifts its
guarantees to [one block](#block-interface) and then [maps over the CFG](#mapping-over-the-cfg).
Lean snippets below omit some bodies, proofs and deriving clauses.
The [C++ allocation contract](#c-allocation-contract) and
[projection](#c-projection) describe how the backend uses that result.

### Why one block is enough

Following a branch from A through a new helper H to B looks like a
whole-graph problem. Two decisions make the proof local.

1. Allocation reconciles edge arguments with B's parameters. A already
   owns the complete exit and arm sequences. We can compare their effects
   for arbitrary incoming values without inspecting B. Even on a backedge,
   B's entry transfers belong to the next block execution.
2. Each helper belongs to exactly one source and arm. First prove the
   copies correct on A's logical edge. Then check the [routing of each arm](#assembling-outgoing-arms).

Mapping over source IDs gives the CFG. Only the proof that targets
resolve needs to know that B exists.

### One branch through both stages

```text
Allocated A     ConditionalBranch i7, true B, false C
Exit            [{ x1 ← stack[0] }]
True moves      [{ x2 ← x1 }]
False moves     []

Materialized A  ConditionalBranch i7
                  true  B  [LoadStack x1 ← stack[0], Mov x2 ← x1]
                  false C  [LoadStack x1 ← stack[0]]

Assembled A     ConditionalBranch i7, H₁, H₂
          H₁    LoadStack x1 ← stack[0]
                Mov x2 ← x1
                UnconditionalBranch h₁, B
          H₂    LoadStack x1 ← stack[0]
                UnconditionalBranch h₂, C
```

[Spill splitting](../src/jit/register_assigner.cpp) can place the reload
at exit. Both arms need a helper even though the false arm has no moves
of its own. The true arm reuses the load into `x1`. Only GPR copies
are shown.

## Transfer model

Consider a single uninterrupted sequence of parallel transfers in one
register class. Lowering must preserve the origin of every program
location. It may use two reserved scratch registers. Original instructions
are opaque and separate adjacent sequences.

### Registers and locations

[Transfer.lean](../proofs/jit/CloverJIT/Transfer.lean) indexes registers, slots and copies by class.

```lean
inductive RegisterClass where
  | gpr
  | simd

structure ProgramRegister (cls : RegisterClass) where
  index : Nat

inductive ScratchRegister (cls : RegisterClass) where
  | saved
  | temporary

abbrev AnyRegister (cls : RegisterClass) :=
  ProgramRegister cls ⊕ ScratchRegister cls

structure StackSlot (cls : RegisterClass) where
  index : Nat

inductive Location (cls : RegisterClass) (R : Type) where
  | reg (r : R)
  | stack (slot : StackSlot cls)

abbrev ProgramLocation (cls : RegisterClass) :=
  Location cls (ProgramRegister cls)

abbrev AnyLocation (cls : RegisterClass) :=
  Location cls (AnyRegister cls)

def ProgramLocation.embed {cls : RegisterClass} :
    ProgramLocation cls → AnyLocation cls
  | .reg r => .reg (.inl r)
  | .stack slot => .stack slot
```

The allocator assigns program locations. Inserted copies can also use
the two scratch roles of their class. The C++ projection adapter binds
those roles to target registers.

A `StackSlot` index identifies abstract storage. Its class describes a
particular use of that storage. The allocator can reuse one index for a
different class in a later sequence. The C++ input adapter uses
the resolved frame offset as the identity of a stack cell.

### Transfer types

A parallel phase maps destinations to their simultaneous sources.
Missing destinations keep their contents. The location type determines
whether the map can mention scratch.

```lean
structure Assignment (L : Type) where
  dst : L
  src : L

abbrev Provenance (L : Type) := List (Assignment L)

structure ParallelTransfer (cls : RegisterClass) where
  assignments : Provenance (ProgramLocation cls)
  unique : (assignments.map Assignment.dst).Nodup

abbrev CopyProvenance (cls : RegisterClass) :=
  Provenance (AnyLocation cls)

abbrev TransferSequence (cls : RegisterClass) :=
  List (ParallelTransfer cls)

abbrev Sequence := (cls : RegisterClass) → TransferSequence cls
```

In `{x1 ← x2, x2 ← x1}` the registers swap. Each subsequent phase
reads the previous result and may write either destination again.
An empty sequence leaves all locations unchanged.

The [allocator's bundles](../src/jit/allocation_problem.h) supply the
class even for stack-to-stack transfers. Within a phase, `unique`
requires distinct destinations, including self-copies. Lean erases
this proof at runtime.

| Requests in one phase | Validity |
|---|---|
| `{ x2 ← x1, x3 ← x1 }` | Valid fan-out |
| `{ x2 ← x1, x2 ← x1 }` | Invalid even with identical sources |
| `{ x2 ← x1, x2 ← x3 }` or `{ x2 ← x2, x2 ← x1 }` | Invalid duplicate destination |

The [publication verifier](../src/jit/allocation_verifier.cpp) rejects
duplicates before composition. A later phase may write the same location.

### Inserted copies

A move stays within one register class. Loads and stores connect a
register to a stack slot of the same class. A direct stack-to-stack copy
is unrepresentable.

```lean
inductive InsertedCopy (cls : RegisterClass) where
  | mov (dst src : AnyRegister cls)
  | loadStack (dst : AnyRegister cls) (src : StackSlot cls)
  | storeStack (dst : StackSlot cls) (src : AnyRegister cls)

abbrev Copies := (cls : RegisterClass) → List (InsertedCopy cls)
```

## Transfer semantics

### Tracing a destination back to its origin

A lookup follows exactly one assignment. If the phase leaves the queried
location untouched, its origin is the location itself.

```lean
def lookup {L : Type} [DecidableEq L] (phase : Provenance L) (loc : L) : L :=
  match phase.find? (fun t => decide (t.dst = loc)) with
  | some t => t.src
  | none   => loc

def origin {L : Type} [DecidableEq L]
    (phases : List (Provenance L)) (dst : L) : L :=
  phases.foldr lookup dst
```

This [right fold](../proofs/jit/CloverJIT/TransferEffect.lean) is the specification for both parallel phases and inserted
copies. For `[p, q]` in execution order, it computes `lookup p (lookup q dst)`.
The empty list gives identity. The specification never builds a combined
map.

### Interpreting inserted copies

Each inserted copy becomes a singleton phase over all locations.
Keep copies in execution order. The fold visits them backwards.

```lean
def copyPhase {cls : RegisterClass} : InsertedCopy cls → CopyProvenance cls
  | .mov dst src        => [⟨.reg dst, .reg src⟩]
  | .loadStack dst src  => [⟨.reg dst, .stack src⟩]
  | .storeStack dst src => [⟨.stack dst, .reg src⟩]
```

For the parallel swap `{x1 ← x2, x2 ← x1}`, one lookup for `x2` returns
`x1`. Following the second assignment within that phase would undo the
swap. For the sequential lowering, trace the same destination back through
each copy, where `s` is the saved scratch register.

| Copy visited, last to first | Query before lookup | Query after lookup |
|---|---|---|
| Mov x2 ← s | x2 | s |
| Mov x1 ← x2 | s | s |
| Mov s ← x1 | s | x1 |

Omitting the save leaves the origin at `s`. An overwritten scratch read
that affects no final program location remains harmless.

### Common comparison type

The scheduled side embeds the origin after the fold. The lowered side
embeds the destination before the fold. Both functions query only program
destinations and retain scratch as a possible origin.

```lean
abbrev ClassEffect (cls : RegisterClass) :=
  ProgramLocation cls → AnyLocation cls

def scheduledOrigin {cls : RegisterClass}
    (phases : TransferSequence cls) (dst : ProgramLocation cls) :=
  origin (phases.map ParallelTransfer.assignments) dst

def scheduledEffect {cls : RegisterClass}
    (phases : TransferSequence cls) : ClassEffect cls :=
  fun dst => ProgramLocation.embed (scheduledOrigin phases dst)

def copyEffect {cls : RegisterClass}
    (copies : List (InsertedCopy cls)) : ClassEffect cls :=
  fun dst => origin (copies.map copyPhase) (ProgramLocation.embed dst)

abbrev TransferEffect :=
  (cls : RegisterClass) → ClassEffect cls
```

Each fold covers one uninterrupted sequence. Stop at every original
instruction, including an original SSA move. No origin crosses a control-flow transition.
A helper starts its own sequence with arbitrary scratch contents.

## Lowering transfers

### Composition

[Composition](../proofs/jit/CloverJIT/Composition.lean) uses the
[same right fold](#tracing-a-destination-back-to-its-origin) to build the sparse parallel transfer consumed by the resolver. Scan
phases in execution order and assignments in their published order.
Collect each destination once, at its first appearance. For each one,
trace its origin backwards through the entire sequence and omit the
assignment if the origin equals the destination.

```lean
variable {cls : RegisterClass}

abbrev NormalizedTransfer (cls : RegisterClass) :=
  { ts : ParallelTransfer cls // ∀ t ∈ ts.assignments, t.dst ≠ t.src }

def composedAssignments (phases : TransferSequence cls) :
    Provenance (ProgramLocation cls) :=
  (distinctDestinations phases).filterMap fun dst =>
    let src := scheduledOrigin phases dst
    if dst = src then none else some ⟨dst, src⟩

def compose (phases : TransferSequence cls) : NormalizedTransfer cls

def resolve (transfer : NormalizedTransfer cls) : List (InsertedCopy cls)

def lowerSequence (phases : TransferSequence cls) : List (InsertedCopy cls) :=
  resolve (compose phases)
```

`compose` packages the result with two proofs. First appearance gives
unique destinations even after cancellation and reinsertion. Filtering
removes final identities while preserving survivor order.

```text
Exit              { x2 ← x1, x1 ← x2 }
Edge              { x3 ← x2, x1 ← x2 }
Destinations      [x2, x1, x3]
Origins           [x1, x1, x1]
Composed          { x2 ← x1, x3 ← x1 }
```

Both edge reads see the original `x1`. The write to `x1` restores it,
so the resolver never has to break the intermediate swap. Two consecutive
swaps of the same pair cancel entirely.

### Resolution

Embed the normalized sources in order with `ProgramLocation.embed`.
A destination is **ready** when no pending assignment reads it.
Initialize each flag by scanning all sources.

```lean
structure PendingAssignment (cls : RegisterClass) where
  dst   : ProgramLocation cls
  src   : AnyLocation cls
  ready : Bool

inductive Substitution (cls : RegisterClass) where
  | save (src : ProgramLocation cls)
  | reuseLoad (slot : StackSlot cls) (dst : ProgramRegister cls)

def Substitution.apply (sub : Substitution cls) (src : AnyLocation cls) :
    AnyLocation cls :=
  match sub with
  | .save old =>
      if src = ProgramLocation.embed old then .reg (.inr .saved) else src
  | .reuseLoad slot dst =>
      if src = .stack slot then .reg (.inl dst) else src

def redirect (pending : List (PendingAssignment cls))
    (sub : Option (Substitution cls)) : List (PendingAssignment cls) :=
  match sub with
  | none => pending
  | some r => pending.map fun a => { a with src := r.apply a.src }
```

Resolve one assignment `d ← s` per step. Scan in pending order and
choose the first ready assignment at the best priority, using current
sources after redirects. If none is ready, choose the first assignment.

| Priority | Destination | Source | Copies |
|---|---|---|---|
| 1 | Program register | Register or stack | Move or load |
| 2 | Stack | Register | Store |
| 3 | Stack | Stack | Load and store |

Each step selects at most one source substitution.

| Case | Copies in execution order | Substitution for surviving reads |
|---|---|---|
| No destination ready | Save `d` in `saved`, then emit `d ← s` | `some (.save d)` |
| Ready load from `slot` into program register `dst` | Emit the load | `some (.reuseLoad slot dst)` |
| Any other ready assignment | Emit `d ← s` | `none` |

For a stack-to-stack copy, load into `temporary` and store from it.
Neither substitution can introduce `temporary` as a pending source or
redirect an existing scratch read.

Remove the chosen assignment, redirect surviving sources in order and
[update readiness](#cached-readiness). Repeat until empty. First appearance
during composition and stable removal determine all ties and cycle starts.
[Lean](../proofs/jit/CloverJIT/Resolver.lean) selects a bounded index
(`Fin ps.length`) using a private minimum search. [C++](../src/jit/transfer_resolver.cpp)
uses `std::ranges::min_element` and stable vector erasure. Both select the
first minimum, even for commuting copies.

### Breaking cycles and reusing loads

If no destination is ready, every destination occurs as a source.
There are `n` distinct destinations and exactly `n` source occurrences,
so each destination occurs as a source exactly once. Two facts follow.

- No pending assignment reads `saved`, so it is free for the cycle save.
- Even if `d ← s` is a load, it is the only read of `s`. Removing it
  leaves no other read of that slot to redirect. Only `d → saved` is
  needed.

```text
Pending         { x1 ← x2, x2 ← x3, x3 ← x1 }
Step copies     Mov saved ← x1, Mov x1 ← x2
Remaining       { x2 ← x3, x3 ← saved }
```

A ready load can instead have multiple readers. One substitution
redirects them all.

```text
Pending         { stack[1] ← stack[0], x0 ← stack[0], x1 ← stack[0] }
Load            LoadStack x0 ← stack[0]
Redirected      { stack[1] ← x0, x1 ← x0 }
Ready copies    Mov x1 ← x0, StoreStack stack[1] ← x0
```

The first load establishes the final contents of `x0`. No later copy
can overwrite it. The resolver reuses the load for register and stack
destinations without searching emitted instructions.

A store can release a register for a load. Prefer that store over a
ready stack-to-stack copy so the latter can reuse the loaded value.

```text
Pending     { stack[1] ← stack[0], stack[2] ← x0, x0 ← stack[0] }

Emitted     StoreStack stack[2] ← x0
            LoadStack  x0       ← stack[0]
            StoreStack stack[1] ← x0
```

Initially `x0` is blocked. The first store releases it. The load then
redirects the remaining read of `stack[0]` to `x0`, saving a second load.

### Cached readiness

At every recursive call the flag accounts for **all** readers, including
assignments whose own destinations are ready.

```lean
∀ a ∈ pending, a.ready = true ↔
  ∀ b ∈ pending, b.src ≠ ProgramLocation.embed a.dst
```

After `d ← s`, **only the assignment writing `s` can become newly ready**.
Removing the assignment consumes one read of `s`. A load redirect consumes
the rest. A cycle save redirects reads of `d`, which leaves the list in
this step. Neither redirect introduces a reader of a remaining destination.
The new source is either `saved` or a register whose write is complete.

For `[x1 ← x2, x2 ← x3, x4 ← x2]`, removing `x1 ← x2` leaves `x2`
blocked because `x4` still reads it. Removing `x4 ← x2` releases `x2`.

Both implementations redirect surviving reads before checking readiness.
Lean's `updateReady` tests for remaining readers and maps over the survivors
if there are none. C++ skips the check for a consumed scratch source.
For a program source, it calls `has_reader` and, if no reader remains,
finds the unique pending writer, if any, and sets its flag.

### Termination and cost

Every recursive call removes exactly one assignment, even when the step
starts with a save. Pending list length is the termination measure.

For `m` assignments across `p` phases in one class, linear searches
collect `d` distinct destinations in O(p + m·d) time. Each `scheduledOrigin`
query visits all phases and scans at most `m` assignments. Composition
takes O((d + 1)·(p + m)) time, at most quadratic in the input size,
including empty phases.

For `n` entries after composition, initialize readiness in O(n²) time
with linear searches. Each step can select a ready assignment, redirect
sources, remove one assignment and update readiness in O(n) time.
Resolution remains **O(n²)** without a separate ready list or reader counts.
In Debug builds an additional assertion recomputes readiness for every
survivor after each step. This independent check takes O(n³) overall.

## Proof of transfer lowering

The [sequence proof](../proofs/jit/CloverJIT/SequenceProofs.lean) establishes
two properties. The [effect](#common-comparison-type)
of the emitted copies must equal that of the parallel phases, and every
program location used by a copy must occur in the input sequence.

### Composition correctness

The [Lean proof](../proofs/jit/CloverJIT/CompositionProofs.lean) establishes
that `distinctDestinations` contains exactly the written locations, each
once. It then splits on whether the scheduled origin equals the destination.

- **Identity.** The composed transfer has no entry for this destination.
  Lookup returns the destination itself. This covers both cancelled writes
  and locations that were never written.
- **Nonidentity.** An unwritten location keeps its origin, so a changed
  location must have been written. Composition retains it and records
  its scheduled origin as the source.

Both cases establish the same equality for every program destination.

```lean
lookup (compose phases).val.assignments dst = scheduledOrigin phases dst
```

The separate `compose_locations` theorem accounts for both endpoints.
Every retained destination was written. Tracing an origin backwards
either leaves the query unchanged or finds a source in an input phase.
This supplies the composition part of [location preservation](#no-new-program-locations).

### One resolver step

Interpret the pending list as one parallel phase
over `AnyLocation`. Embed each destination, keep the source (including
`saved`) and ignore the cached readiness flag. The same [right fold](#tracing-a-destination-back-to-its-origin)
used for composition also interprets this step's copies followed by
the remaining parallel phase.

```lean
structure StepResult (cls : RegisterClass) where
  copies    : List (InsertedCopy cls)
  remaining : List (PendingAssignment cls)

def pendingPhase (ps : List (PendingAssignment cls)) : CopyProvenance cls :=
  ps.map fun a => ⟨ProgramLocation.embed a.dst, a.src⟩

def pendingEffect (ps : List (PendingAssignment cls)) : ClassEffect cls :=
  fun dst => lookup (pendingPhase ps) (ProgramLocation.embed dst)
```

For every nonempty pending list `ps` satisfying the resolver invariants,
let `r` be the result of one step. [`step_correct`](../proofs/jit/CloverJIT/ResolverProofs.lean)
establishes the following for every program destination `dst`.

```lean
pendingEffect ps dst =
  origin (r.copies.map copyPhase ++ [pendingPhase r.remaining])
    (ProgramLocation.embed dst)
```

For the swap `{ x1 ← x2, x2 ← x1 }`, the first step emits the save
and the write to `x1`, leaving `{ x2 ← saved }` pending. Querying `x2`
finds `saved` in this remaining phase. The write to `x1` leaves the query
unchanged. The save takes it back to `x1`, exactly as in the
[sequential trace](#interpreting-inserted-copies).

The step proof splits on the [substitution rule](#resolution).

- With `none`, the ready write destroys no pending source.
- For `reuseLoad slot dst`, show that the emitted load into `dst` gives
  every redirected read the original contents of `slot`.
- For `save d`, show that the save precedes the overwrite of `d`. The
  [counting argument](#breaking-cycles-and-reusing-loads) protects
  `saved` and rules out a second substitution. The chosen assignment
  cannot read its own destination because identities are absent.

The [invariant proof](../proofs/jit/CloverJIT/ResolverInvariants.lean) reestablishes
distinct destinations, no identities, accurate
[ready flags](#cached-readiness) and absence of `temporary` as a source.
Each substitution introduces a register outside the remaining destinations.

### Full resolution

The proof proceeds by induction on the length of `ps`. The empty list has
identity effect. For the recursive case, split the fold using

```lean
origin (xs ++ ys) loc = origin xs (origin ys loc)
```

By induction, the recursive copies have the same effect as the remaining
phase on every program destination. Their origin can be a scratch
register. Pass it unchanged to the fold over this step's copies. The
one-step equality finishes the case without tracking earlier output.
Initially the pending list embeds the normalized transfer, giving

```lean
copyEffect (resolve pending) = scheduledEffect [pending.val]
```

Together these give the whole-sequence theorem by function extensionality.
No intermediate phase boundary needs to appear in the emitted copies.

```lean
scheduledEffect phases = copyEffect (lowerSequence phases)
```

### No new program locations

For each sequence and class, every program location read or written by
an inserted copy must occur in that input sequence. Quantifying over
`ProgramLocation cls` exempts exactly the two scratch roles.

```lean
theorem lowerSequence_locations {cls : RegisterClass}
    (phases : TransferSequence cls)
    (loc : ProgramLocation cls) :
    UsesLocation (lowerSequence phases) (ProgramLocation.embed loc) →
      MentionsLocation phases loc
```

The proof has two steps. Composition selects destinations and origins
from the input phases. Resolution uses only those endpoints and the
two scratch roles. This rules out extra frame slots and preserves
the allocator's [slot class guarantee](#uninterrupted-transfer-sequences).

Effect equality alone would accept `LoadStack saved ← stack[9999]` for
an empty sequence. Only scratch changes, yet the load could read outside
the frame. The location theorem rejects it.

## Block interface

The [sequence proof](#proof-of-transfer-lowering) applies wherever copies
can run uninterrupted. The block model identifies those positions and
keeps each one visible through lowering and comparison.

### Allocated block

Attach each of the four [transfer points](../src/jit/allocation_problem.h)
to the construct that owns it. Each point supplies an ordered sequence
of zero or more parallel transfers per register class. The Lean input omits
SSA parameters and edge arguments. The [C++ projection](#assembling-the-emission-cfg)
retains original parameter definitions and outgoing argument references.

```lean
structure Instruction (T : Type) where
  id     : InstructionId
  before : T

structure Edge (T : Type) where
  target : BlockId
  moves  : T

inductive AllocatedTerminator where
  | unconditionalBranch (id : InstructionId) (exit : Sequence)
      (edge : Edge Sequence)
  | conditionalBranch (id : InstructionId) (exit : Sequence)
      (trueEdge falseEdge : Edge Sequence)
  | terminal (id : InstructionId)

structure AllocatedBlock where
  entry            : Sequence
  body             : List (Instruction Sequence)
  beforeTerminator : Sequence
  terminator       : AllocatedTerminator
```

A target `BlockId` is an opaque value. The block needs no ID of its own
and no graph lookup. Every logical terminator keeps its source `InstructionId`,
including an unconditional branch. The true and false edges are distinct
even when their targets coincide. Fallthrough depends on emission layout.

`terminal` represents an original instruction with no outgoing block edges.
In the [Machine emitter](../src/jit/aarch64_cfg_emitter.cpp) these are
`Return`, `BareReturn` and `ResumeInInterpreterWithSideExit`.
A terminal can have a `beforeTerminator` sequence and has no exit or edge
transfers. The separate `ExitToInterpreter` ending a side-exit region
is outside the block traversal.

### One block shape after scheduling

Each instruction keeps its `before` field, even when empty. This lets
the proof compare positions directly. Only the C++ builder flattens
copies into the instruction stream.

```lean
inductive Arm where
  | unconditional
  | trueEdge
  | falseEdge

inductive Terminator (E : Type) where
  | unconditionalBranch (id : InstructionId) (edge : E)
  | conditionalBranch (id : InstructionId) (trueEdge falseEdge : E)
  | terminal (id : InstructionId)

def Terminator.map {E F : Type} (f : Arm → E → F)
    (t : Terminator E) : Terminator F

structure Block (T E : Type) where
  body             : List (Instruction T)
  beforeTerminator : T
  terminator       : Terminator E

abbrev TransferBlock (T : Type) := Block T (Edge T)

def Block.map {T U : Type} (f : T → U)
    (b : TransferBlock T) : TransferBlock U

abbrev MaterializedBlock := TransferBlock Copies
```

`Terminator.map` preserves the constructor and instruction ID and passes
each edge and its arm to the mapping function. Projection uses the arm to
identify a helper. `Block.map` keeps the targets and applies `f` to every
`before`, `beforeTerminator` and edge's `moves` in place.

| Stage | Block type | Contents at each position |
|---|---|---|
| Scheduled | `TransferBlock Sequence` | Ordered parallel phases |
| Materialized | `TransferBlock Copies` | Sequential copies |
| Described | `TransferBlock TransferEffect` | Origin of each program destination |

All three keep register classes separate. A [position](../proofs/jit/CloverJIT/Block.lean)
identifies the same transfer point in each representation.

```lean
inductive Position where
  | body (index : Nat)
  | beforeTerminator
  | edge (arm : Arm)

def Block.atPosition {T : Type} (b : TransferBlock T) : Position → Option T
```

Body indices start at zero. Lookup returns `none` for an out-of-range
index or an absent arm. A present position with no transfers still
returns `some`.

## Transfer placement

### Uninterrupted transfer sequences

`schedule` defines the boundaries once for both lowering and the proof.
In the table, `++` appends whole phase lists per class.

```lean
abbrev ScheduledBlock := TransferBlock Sequence

def appendSequences (a b : Sequence) : Sequence :=
  fun cls => a cls ++ b cls

def schedule (b : AllocatedBlock) : ScheduledBlock
```

| Position | Scheduled sequence per class |
|---|---|
| First body instruction | `entry ++ before` |
| Later body instruction | `before` |
| Terminator with an empty body | `entry ++ beforeTerminator` |
| Terminator with a nonempty body | `beforeTerminator` |
| Unconditional edge or selected conditional arm | `exit ++ edge.moves` |

**The allocator guarantees one class per stack slot index throughout
each scheduled sequence.** Check reads and writes across the entire
concatenation. A GPR exit store followed by a SIMD edge load from the
same slot violates the contract even if each phase is valid in isolation.
The Lean theorem compares effects within each class. This allocator
guarantee lets C++ emit the classes consecutively.

### Exit and edge order

In the [branch example](#one-branch-through-both-stages), suppose `i7`
tests `x1`. Hoisting the reload could change the selected arm. Combining
exit and true-edge writes in one parallel phase would give `x2` the old
`x1`. Run the full exit after the branch on either arm, then the arm's
own transfers.

The [October script plan](jit-allocation-materialization-script.md#block-exit-and-edge-transfer-placement)
and the retired materializer selected exit transfers according to the
arguments needed on each edge.
Dropping a write would require a separate argument that it cannot be observed.
The model makes no such liveness assumption.

### Duplicate arguments

In the [duplicate-argument failure](jit-allocation-materialization-script.md#required-duplicate-edge-alias-regressions),
two argument positions carry the same value in `x6`. The destination needs
it in both `x13` and `x6`. The edge requires just `Mov x13 ← x6`.
The unchanged `x6` needs no copy, alias substitution or new definition.
The provenance comparison checks both locations. The [allocator regression](../tests/test_jit_register_allocator.cpp)
checks that single move. The [bisect execution test](../tests/test_aarch64_execution.cpp)
explicitly compiles the loop where `hi = mid` keeps `mid` live in two
argument positions, then checks results on both paths.

### Lowering a scheduled block

```lean
def lower (s : Sequence) : Copies :=
  fun cls => lowerSequence (s cls)

def materialize (b : AllocatedBlock) : MaterializedBlock :=
  Block.map lower (schedule b)
```

`lower` handles an empty list, a fixed operand sequence and an exit
followed by edge moves. It needs no instruction or target ID.

## Proof of block materialization

First check that scheduling puts every phase in its intended position.
Then lift the two sequence properties through `Block.map`.

### Coverage of attached transfers

Compare ordered phase lists per class, including multiplicity.
Even when `p` and `q` have identical assignments, `[p, q]` differs
from `[p]`. No phase IDs are needed.

[The coverage proof](../proofs/jit/CloverJIT/BlockProofs.lean) compares
`(schedule b).atPosition pos` for each class with `b.phasesAt cls pos`,
which reads the [placement table](#uninterrupted-transfer-sequences)
directly from the input attachments. The proof covers both arms even
when their targets coincide. Separate structural theorems preserve
instruction IDs and order, terminator kind and ID, and each arm's target.

Both descriptions use `schedule`, so their equality alone could mask a
placement error. Check the table independently with zero, one and many
phases. For exit `[p, q]`, true moves `[r, s]` and empty false moves,
expect `[p, q, r, s]` and `[p, q]`. Check that the
[edge reads the exit result](#exit-and-edge-order).

### Equality of block descriptions

```lean
abbrev DescribedBlock := TransferBlock TransferEffect

def describeSequence (s : Sequence) : TransferEffect :=
  fun cls => scheduledEffect (s cls)

def describeCopies (ops : Copies) : TransferEffect :=
  fun cls => copyEffect (ops cls)
```

For any `cls`, `lower s cls` is exactly that class's `lowerSequence`
result. The sequence theorem and function extensionality give the first
equality below. The second is the usual composition law for `Block.map`,
proved using `List.map_map` for the body and cases on the terminator.

```lean
describeCopies ∘ lower = describeSequence
Block.map g (Block.map f b) = Block.map (g ∘ f) b
```

Together they give equality of the two descriptions. Each position
starts with identity provenance, even across an original move.

```text
Instruction   Copies before it                     Nonidentity origins
i7            Mov x2 ← x1, Mov x3 ← x2             x2 ↦ x1, x3 ↦ x1
i8            StoreStack stack[0] ← x3             stack[0] ↦ x3
```

After `i7`, the origin of `x3` is `x3` again. The proof makes no assumption
about what `i7` did to it.

### Block theorem

Position lookup commutes with mapping.

```lean
(Block.map f b).atPosition pos = (b.atPosition pos).map f
```

This lifts the location theorem through the same traversal.
`UsesOnlyScheduledLocations` relates each scheduled position to the
corresponding copy list, separately for each class. A mention elsewhere
in the block is insufficient.

```lean
theorem materialize_sound (b : AllocatedBlock) :
    let scheduled := schedule b
    let out := materialize b
    Block.map describeSequence scheduled = Block.map describeCopies out ∧
      UsesOnlyScheduledLocations scheduled out
```

### Instruction preservation

Project the equal descriptions onto body IDs and use the fact that
`schedule` preserves them. The same argument preserves the terminator
kind, terminator ID and the target of each arm.

```lean
theorem materialize_preserves_originals (b : AllocatedBlock) :
    (materialize b).body.map Instruction.id = b.body.map Instruction.id
```

## Assembling outgoing arms

Decide once per edge whether it needs a helper. The terminator stores
that decision together with the original target.

```lean
inductive LoweredArm where
  | direct (target : BlockId)
  | viaHelper (copies : Copies) (target : BlockId)

def lowerArm (edge : Edge Copies) : LoweredArm :=
  if (edge.moves .gpr).isEmpty && (edge.moves .simd).isEmpty then
    .direct edge.target
  else
    .viaHelper edge.moves edge.target

def assembleBlock (b : MaterializedBlock) : Block Copies LoweredArm :=
  { body := b.body
    beforeTerminator := b.beforeTerminator
    terminator := b.terminator.map (fun _ edge => lowerArm edge) }
```

Only projection needs the source ID. Derive the next block and the
helper contents from the same arm.

```lean
inductive EmissionBlockId where
  | original (id : BlockId)
  | helper (source : BlockId) (arm : Arm)

structure HelperBlock where
  copies : Copies
  target : BlockId

def LoweredArm.next (source : BlockId) (arm : Arm) :
    LoweredArm → EmissionBlockId
  | .direct target => .original target
  | .viaHelper _ _ => .helper source arm

def LoweredArm.helper : LoweredArm → Option HelperBlock
  | .direct _ => none
  | .viaHelper copies target => some ⟨copies, target⟩
```

A helper executes its copies and branches unconditionally to
`.original target`. Its target type excludes a second helper hop.
The pair `(source, arm)` identifies the helper in Lean. Its unconditional
jump is implicit in `HelperBlock.target`. C++ allocates a fresh block and
branch instruction for it. Equal targets
and self-edges require no special handling.

### Arm routing theorem

The [assembly proof](../proofs/jit/CloverJIT/AssemblyProofs.lean) preserves
the body, copies before the terminator, terminator kind and original
instruction ID. It establishes these cases for every arm.

| Arm in the materialized block | Next block | Helper lookup |
|---|---|---|
| Absent | No such arm | `none` |
| Both lists empty | `.original edge.target` | `none` |
| Either list nonempty | `.helper source arm` | `some ⟨edge.moves, edge.target⟩` |

A `terminal` has no arms and therefore no helpers. For each present arm,
the projections agree by construction. The proof checks that `lowerArm`
chose the right case and preserved the copies and target. The
[block theorem](#block-theorem) establishes the effect of those copies.

## Mapping over the CFG

```lean
abbrev AllocatedCFG := BlockId → Option AllocatedBlock
abbrev EmissionCFG := BlockId → Option (Block Copies LoweredArm)

def transformCFG (cfg : AllocatedCFG) : EmissionCFG :=
  fun id => (cfg id).map (assembleBlock ∘ materialize)
```

To look up an original, project its terminator with
`Terminator.map (LoweredArm.next source)`. To look up a helper, find
the source block, select the requested terminator arm and apply
`LoweredArm.helper`. A missing source or absent arm yields `none`.

### CFG theorem

The [assembly proofs](../proofs/jit/CloverJIT/AssemblyProofs.lean) establish
that the transformed CFG has the same original block IDs as the input.
By the [arm routing theorem](#arm-routing-theorem), every helper has
exactly one referring arm and every helper reference resolves. Each
arm reaches its original target with the scheduled effect and uses only
scheduled program locations. If all input targets exist, all emitted
targets resolve. No enumeration, entry point or induction over paths
is needed.

`transformCFG_sound` compares the copies reached through the projected
terminator and helper lookups with the original attachments at each
position. The Lean proof ends here. The [differential tests](#differential-tests-for-the-materializer)
check the C++ builder against these projected results.

## C++ allocation contract

### Target configuration

[AllocationConstraints](../src/jit/allocation_constraints.h) requires exactly
one GPR and one SIMD definition. An unused class may have an empty allocation
order. Each [definition](../src/jit/physical_register.h) requires a
`ScratchPair` with both `saved` and `temporary`. Its [constructor](../src/jit/physical_register.cpp)
rejects duplicates, wrong-class registers and overlap with the allocation
order. `materialization_scratch()` returns both validated pairs by class.

[AArch64](../src/jit/aarch64_allocation_constraints.cpp) already reserves
`x16` and `x17` for GPRs and `v30` and `v31` for SIMD. With a validated
pair, the resolver is total even for an all-stack cycle.

### Allocator output

[`allocate_registers`](../src/jit/register_allocator.cpp) prepares the problem,
assigns bundles, creates the frame layout, publishes the allocation and
verifies it against the original CFG. It returns a `PublishedAllocation`
or a `RegisterAllocationError`.

The [backend](../src/jit/aarch64_backend.cpp) calls `allocate_and_materialize`.
After successful allocation it passes the original graph, published schedule
and target scratch pairs to `materialize_cfg`. The resulting
[`AllocationAndCFG`](../src/jit/aarch64_backend.h) owns the publication and
the branch overlay through observation and emission. Both graphs live in
the same compilation session.

```cpp
class PublishedAllocation
{
public:
    const ResolvedTransferSchedule &transfers() const;
    const OccurrenceAssignments &assignments() const;
    uint32_t managed_frame_spill_extent() const;
};
```

The [published result](../src/jit/allocation_publication.h) owns the
resolved schedule and the occurrence lookup tables. During
[publication](../src/jit/allocation_publication.cpp), both views share one
temporary index from occurrences to final bundles and one frame layout.
Bundle IDs, fragments and abstract spill slots stay private to allocation.
Materialization borrows only the schedule and returns the
rebuilt CFG and [instruction ID overlay](#instruction-id-overlay). The
backend combines the overlay with occurrence lookup for the
[observer](#compilation-observer) and emitter.

The [`TransferSchedule` concept](../src/jit/transfer_schedule.h) pairs the
[existing transfer points](../src/jit/allocation_problem.h) with the
original CFG to obtain an [allocated block](#allocated-block).

```cpp
struct Transfer
{
    RegisterClass register_class;
    PhysicalLocation source;
    PhysicalLocation destination;
};

using ParallelTransfer = std::span<const Transfer>;
using TransferSequence = absl::InlinedVector<ParallelTransfer, 2>;
```

The four queries `entry(block)`, `before(id)`, `exit(block)` and `edge(edge)`
return a `TransferSequence` by value in execution order. Each sequence
owns its phase descriptors, with room for two inline. Each descriptor
borrows transfers that the provider keeps alive and stable throughout
materialization. This lets the caller concatenate phases without copying
transfers or borrowing a query's local descriptor array. Composition and
resolution take the sequence by const reference. An empty sequence means
no transfers.
The builder queries exit once per branch. Each edge query uses the
original `BlockEdge *`, so arms sharing a target remain distinct.

[`compose_transfers`](../src/jit/transfer_composition.cpp) takes a register
class and a sequence. It returns one owning vector in the same
[first-destination order](#composition) as Lean.

### Publishing transfers after assignment

[`assign_bundles`](../src/jit/register_assigner.cpp) keeps the
`BundleTransferSchedule` internal while [splitting](../src/jit/bundle_splitter.cpp)
can remap bundle IDs. After assignment, spilling and
[edge reconciliation](../src/jit/allocation_bundles.cpp), publication has
the final bundle partition and the CFG metadata needed for frame layout.

- The input adapter translates each final
  [`ProgramLocation`](../src/jit/bundle_location_assignments.h) to a
  [`PhysicalLocation`](../src/jit/physical_location.h). Keep registers
  and fixed stack locations unchanged. Resolve each `SpillSlotId` using
  the [shared frame layout](#shared-frame-layout). Carry the register
  class even for stack-to-stack transfers.
- Group native bundle transfers by `TransferPoint` alone. Publication
  resolves each set into the point's `regular` group. Fixed operand
  fixups remain separate until publication because their destinations
  are required registers and need no destination bundle.
- For each fixup, use the occurrence anchor to find the owning instruction
  and the final covering bundle to find its location after the regular
  phase. Append a copy from there to the required register in
  `fixed_operand_copies`. The emitter's lookup returns that register.
- Return the nonempty groups through `before(id)` in execution order,
  regular first. The materializer consumes the same `TransferSequence`
  as at every other point.

A call can require its first input in `x1` while the allocator spills
that argument from `x2`. The fixed copy must read the newly stored value.
Combining both writes in one parallel phase would read the old slot.

```text
Regular            { stack[0] ← x2 }
FixedOperandCopy   { x1 ← stack[0] }
Composed           { stack[0] ← x2, x1 ← x2 }
```

Ordinary [composition](#composition) recovers the incoming source. This
eliminates the legacy materializer's special search for a regular transfer
feeding a fixed copy.

[Publication](../src/jit/allocation_publication.cpp) builds
[`ResolvedTransferSchedule`](../src/jit/allocation_publication.h) eagerly.
Only points with transfers occupy the map. Lookup returns spans into its
immutable vectors without resolving bundles or recomputing frame offsets.
The prepared problem and native bundle schedule expire after verification.

### Occurrence assignments

[OccurrenceAssignments](../src/jit/allocation_publication.h) owns result
locations, temporary locations and sparse input overrides. Publication and
hand-built fixtures populate it directly. Move the finished tables into
`PublishedAllocation`, which exposes only a const reference.

```cpp
class OccurrenceAssignments
{
public:
    void assign_result(InstructionId id, PhysicalLocation location);
    void assign_temporary(InstructionId id, size_t index, PhysicalLocation location);
    void assign_input(Instruction instruction, size_t index, PhysicalLocation location);

    PhysicalLocation input(Instruction instruction, size_t operand_index) const;
    PhysicalLocation result(InstructionId original_instruction_id) const;
    PhysicalLocation temporary(InstructionId original_instruction_id,
                               size_t temporary_index) const;
};
```

Assign all results and temporaries first. Assign ordinary inputs from
their covering bundles, then assign fixed operands to their required
registers last. Each call to `assign_input` compares the location with
the result of the definition named by the operand. An exact match removes
any earlier override, even when a fixed copy follows a split. A guard
can forward the same live range while defining a new result in a different
register after a split. Using the live range's origin here would disagree
with the fallback lookup. Store an override keyed by
`(original_instruction_id, operand_index)` only when the locations differ
in register, frame offset or stack kind. Two stack locations at the same
offset alias for transfers but must keep their own kinds in occurrence lookup.
This handles splits and two uses of the same definition in different
registers at one instruction. Scheduled transfers handle edge arguments,
so their retained references need no operand lookup. Snapshot operands
have no program-value lookup.

For an input, skip the override lookup if the table is empty. Return a
matching override immediately. Otherwise read the defining instruction ID
with [`instruction.operand_word(operand_index)`](../src/jit/instruction.cpp)
and return its result location. The caller already holds the instruction,
so it needn't decode the operand or pass a separate `ProgramValueRef`.
The assignments object needs no separate storage pointer.

### Shared frame layout

The allocator resolves transfers and occurrence assignments using one
[`AllocationFrameLayout`](../src/jit/allocation_publication.cpp).
Slot `i` maps to `-(ordinary_extent + i + 1)`, where `ordinary_extent` is
the ABI-aligned size of locals and temporaries in frame slots. The
[allocator](../src/jit/register_assigner.cpp) reuses a `SpillSlotId` only
when `previous.end < next.start`. Liveness is half-open, but touching
intervals can put a reload and a store at the same transfer point.
Even spills of the same class need distinct slots at that boundary.
Occurrence lookup and the
[backend's](../src/jit/aarch64_backend.cpp) managed frame spill extent
use the same layout.

Stack equality uses only the signed frame offset, including across
different stack kinds. Preserve the kind for emission. Resolve aliases
before checking destination uniqueness and class consistency. Distinct
cells in one sequence must have distinct offsets. Frame layout is outside
the Lean proof.

**AArch64 addressing limit.** The [address encoder](../src/jit/aarch64_assembler.cpp)
accepts eight-byte slots from `-32` through `4095` relative to the managed
frame pointer. Before emission the backend checks actual stack accesses
against the encoder. An unencodable access returns `StackOffsetOutOfRange`
and automatic tiering leaves the function interpreted. Slot `-33` already
requires another addressing sequence. Both scratch registers can be live during
a stack swap, so a future large-frame implementation must preserve both.

### Allocator verification

The [allocator verifier](../src/jit/allocation_verifier.cpp) checks the
publication independently of the code that constructs it. It walks from
final fragments to covered occurrences, derives spill offsets from the
original CFG's frame metadata and reads fixed input requirements from
instruction constraints. It checks the following invariants.

- Each transfer and fixed operand constraint appears at its owning point
  with the expected endpoints. The verifier compares regular and fixed
  phases in order and accounts for every stored point. This catches
  orphaned entries, including transfers before missing instructions and
  exits on terminals.
- Destinations are unique within each phase after resolving aliases.
  Register classes agree and reserved scratch registers stay out of
  program assignments and transfer endpoints.
- Published results, temporaries and effective inputs agree with the
  verified allocation, including forwarded definitions and fixed copies.
- A stack cell has one class throughout each [uninterrupted sequence](#uninterrupted-transfer-sequences).
  The verifier checks entry with the first instruction and exit separately
  with each arm. Mutually exclusive arms may use different classes for
  a cell untouched by their common exit.

## C++ projection

### Block-local lowering on the source CFG

Production and differential fixtures both use real CFGs. They supply
different schedules to the same [builder](../src/jit/cfg_materializer.h).

```cpp
template<TransferSchedule Schedule>
void MaterializedBlockBuilder::materialize_block(
    const Block &original, const Schedule &schedule);
```

The [builder](../src/jit/cfg_materializer.cpp) allocates all original
blocks before resolving targets, including backedges. Its block method
visits the source instructions once. It combines entry with the first
`before`, which can belong to the terminator. It emits each lowered
sequence before the instruction, then appends the original instruction
unless it is a branch.

For a branch, the builder combines the exit sequence separately with
each arm's transfers, true before false. `make_edge` uses the same original
edge for the target and outgoing arguments. A helper is needed exactly
when either class has surviving copies. The builder records each rebuilt
branch in the [overlay](#instruction-id-overlay). These operations implement
Lean's scheduling, lowering and assembly without allocating intermediate
graphs.

### Assembling the emission CFG

Even an empty or fully cancelled schedule yields a fresh
[`ControlFlowGraph`](../src/jit/control_flow_graph.h) at `IRLevel::Machine`.
The original `MachineSSA` graph remains intact. Both graphs share
[`CompilationStorage`](../src/jit/compilation_storage.h).

Rebuilt originals retain source order, including the mapping of normal
and exception entries. Helpers follow in source and arm order. At each
position the builder emits GPR copies then SIMD copies. The
[slot class guarantee](#uninterrupted-transfer-sequences) keeps them disjoint.

| Construct | Projection |
|---|---|
| Original block | [Append existing parameters](../src/jit/graph_builder.h) in order so local references keep their definitions. Copy `loop_depth`. |
| Body instruction or `terminal` | Reuse the instruction, its ID and any side-exit regions. |
| Conditional or unconditional branch | Build new edges and a new branch. Preserve the condition, if any. |
| Helper | Use no parameters. Inherit the source block's `loop_depth`, even on loop exits, following [edge splitting](../src/jit/graph_rewriter.cpp). |
| Inserted copy or helper branch | Create a fresh instruction with no original occurrence. |

Preserve each arm's outgoing arguments on the edge leaving the rebuilt
source block, including their order and duplicates. These references
record uses of local definitions. Scheduled transfers implement parameter
passing. When an arm routes through a helper, the source → helper edge
carries the original arguments and the helper → target edge carries none.
The helper has no local definitions for the original values.

The [graph builder](../src/jit/graph_builder.cpp) copies the optional
`bytecode_state_order` once per CFG, preserving absence. All blocks share
that mapping for [side-exit emission](../src/jit/aarch64_cfg_emitter.cpp).

### Instruction ID overlay

[Branches reference their own edges](../src/jit/instruction.cpp), so
even a direct edge to a rebuilt successor requires a [new branch](../src/jit/graph_builder.h).
Map each rebuilt branch ID to its original ID. A miss
leaves the ID unchanged. Helper branches need no occurrence lookup.

For the [example](#one-branch-through-both-stages), suppose the new
branch has ID `i93`. Translate `i93` to `i7` inside occurrence lookup.
The condition reference and operand index stay unchanged. Read both
argument lists and branch targets from `i93`.

### Resolving locations during projection

Projection binds `saved` and `temporary` using the
[validated pair](#target-configuration) for that class. It copies program
registers and stack attributes directly from the lowered copies. Only
the input adapter needs to distinguish a spill slot from a fixed cell
when computing an address.

### Machine instructions and verification

The [instruction definitions](../src/jit/instruction.def) admit the reused
`MachineSSA` instructions at `Machine`. Three `Machine`-only instructions
correspond to the alternatives of [`InsertedCopy`](../src/jit/transfer_resolver.h).

| Instruction | Destination attribute | Source attribute |
|---|---|---|
| `RegisterMove` | `PhysicalRegister` | `PhysicalRegister` of the same class |
| `RegisterLoadStack` | `PhysicalRegister` | `StackLocation` |
| `RegisterStoreStack` | `StackLocation` | `PhysicalRegister` |

Both endpoints use [typed instruction attributes](../src/jit/instruction.h).
Register class and number occupy one 32-bit word. Stack kind and signed
frame offset occupy two words. Loads and stores place the stack attribute
**first** for eight-byte alignment. Both fit in three inline slots. The table
shows dataflow direction independently of storage order.

The [AArch64 instruction switch](../src/jit/aarch64_cfg_emitter.cpp)
encodes each operation directly using the register class. All three
instructions have `MachineState` effects and encode `None` for both result
class and representation. They have no `ProgramValueRef` inputs or
occurrence lookups. A same-register move is legal even though the
resolver eliminates identities. The [SSA moves](../src/jit/instruction.def)
`Mov`, `MovF64` and `MovPointer` still define values. Materialization treats
them as opaque original instructions and the emitter looks up their operands
and results. Only the explicit Machine copies perform stack transfers.

[Graph publication](../src/jit/graph_builder.cpp) rebuilds predecessor
edges and runs the [CFG verifier](../src/jit/cfg_verifier.cpp). It checks
copy attributes, operand representations and local definition availability,
including outgoing arguments. Only `Machine` skips argument count and
representation matching against target parameters. The [projection tests](../tests/test_jit_cfg_materializer.cpp)
check exact preservation against the source CFG.

Reused side-exit regions retain `MachineSSA` legality. The three explicit
copy kinds belong only in block bodies. Recovery reads the location
bound at the exit and performs conversions such as `BoxF64` in the
[transition program](../src/jit/transition_program_emitter.cpp).

## Emitter responsibilities

[`EffectiveAssignments`](../src/jit/emission_assignments.h) borrows
the occurrence tables and [branch ID overlay](#instruction-id-overlay).
Only a rebuilt conditional branch has both a new ID and a program input.
Its override key uses the original ID, while the fallback reads the
unchanged operand on the rebuilt instruction. Other inputs and all
results use their own IDs. Temporary lookup translates the ID through
the overlay. Inserted copies carry their own locations.

| Emitter request | Lookup key |
|---|---|
| Input | Original instruction ID and operand index |
| Result | Original instruction ID |
| Temporary | Original instruction ID and temporary index |
| Fixed clobber | Register named directly by the backend |

A temporary requires a lookup before its assigned location can be treated as clobbered.

### Comparison and branch fusion

The emitter uses [`BlockOrder::Forward`](../src/jit/block_order.cpp),
reverse postorder per component starting with the entry blocks and then
covering any unvisited blocks. An unconditional branch to the next block
falls through, including a jump into or out of a helper.

For comparison and branch fusion, the [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp)
uses the emission CFG alone. Check adjacency, the condition and both
outgoing argument lists on the rebuilt graph. Occurrence assignments
supply operand and result registers. An intervening copy prevents fusion.
If either arm passes the boolean, materialize it even when coalescing
eliminates every copy. A successor can read the same register directly.

### Prepare side-exit bindings before emission

A region describes the recovery computation. A binding identifies one
concrete way to supply its inputs. Two uses of the same SSA definition
can reach different locations after a split. Conversely, different
definitions can supply identical locations at their respective exits.
Resolve locations **before** deciding which exits can share code.

```cpp
struct SideExitBinding
{
    SideExitRegionId region;
    std::vector<TransitionLocation> arguments;
};

using SideExitBindingId = DenseId<SideExitBinding>;

class SideExitBindings
{
public:
    SideExitBindingId binding_for(InstructionId owner) const;
    const SideExitBinding &operator[](SideExitBindingId id) const;
    std::span<const SideExitBinding> bindings() const;

private:
    std::vector<SideExitBinding> bindings_;
    absl::flat_hash_map<InstructionId, SideExitBindingId> owners_;
};
```

[`build_aarch64_side_exit_bindings`](../src/jit/aarch64_transition.cpp)
walks blocks in storage order and instructions in program order. For
each side-exit owner, including a terminal, it resolves the trailing
recovery operands by index and converts them to saved-state locations.
The key includes the region ID and all locations in order, including
duplicates. Owners with zero arguments also receive a binding. IDs follow
first occurrence. Only the binding vector and owner map survive construction.

The [emitter](../src/jit/aarch64_cfg_emitter.cpp) builds this table before
trying near literal pools and reuses it on a far-addressing retry.
Each assembly attempt creates its own label per binding ID.

- Each exit branches to the label for its owner's binding.
- Adjacent inline tag guards can fuse only when their `MaskedEqual`
  checks match and their binding IDs agree. The checked values may
  occupy different registers.
- The emitter generates one [transition program](../src/jit/transition_program_emitter.cpp)
  per binding in ID order, using the binding's locations directly.

## Compilation observer

The [backend](../src/jit/aarch64_backend.cpp) exposes both stages through
the optional [`JitCompilationObserver`](../src/jit/jit_compiler.h).
The observer is the only option in `JitCompilerOptions`. The two callbacks
around allocation and materialization see the same graphs as the backend.

| Callback | When | Read-only inputs |
|---|---|---|
| `on_machine_ssa_ir` | After MachineSSA lowering and link register preservation, before allocation | Original `MachineSSA` CFG |
| `on_machine_ir` | After projection and verification, before emission | Published `Machine` CFG and effective occurrence assignments |

The observer borrows the graph and the emitter's occurrence lookup view
for the duration of `on_machine_ir`. It can query a condition directly on
the rebuilt branch because the view handles [ID translation](#instruction-id-overlay).

[`clovervm-jit-dump`](../src/cli/jit_dump.cpp) shows both stages.
The [IR printer](../src/jit/ir_print.cpp) annotates original operands
with the location for that occurrence. It prints explicit copies as
`mov`, `load` or `store` using their attributes, as in the [call example](#production-path).

## Checking Lean and C++ correspondence

### Differential tests for the materializer

Following the [GC verification approach](../proofs/gc/README.md), the
[Lean](../proofs/jit/CloverJIT/MaterializerDifferential/Runner.lean) and
[C++](../tests/materializer_differential/runner.cpp) runners read the same [allocated CFG fixture](../proofs/jit/materializer-differential-format.md#input)
and emit the same [symbolic result](../proofs/jit/materializer-differential-format.md#output)
for the complete assembled CFG before layout or fallthrough elimination.

Lean enumerates original blocks and possible helpers. C++ projects the
published graph back to fixture identities and symbolic locations.
The [projection checks](../proofs/jit/materializer-differential-format.md#producing-comparable-results)
validate facts omitted from JSON, including the branch overlay, concrete
stack attributes and parameter preservation. Derive helper identities
independently of observed branch targets so swapped arms remain visible.
Python checks exact structural equality, including instruction order.

### Differential cases

The [Hypothesis campaigns](../tests/materializer_differential/campaign.py)
vary phase counts at all four points. The [comparator](../tests/materializer_differential/compare.py)
retains the input and runner diagnostics on failure.

| Case | What to exercise |
|---|---|
| Placement | Terminator-only blocks, self-edges, shared successors, equal targets with different moves, cancellation on one arm |
| Composition | Duplicate arguments, cancelling swaps and fan-out after a swap |
| Readiness | A register blocked by a store, multiple readers and a load redirect that frees a write to the same slot |
| Scratch | Disjoint cycles, a stack source shared with a cycle and a stack swap using both scratch roles |
| Classes | Both classes on one edge, consistent slot classes within each sequence and reuse after an opaque instruction |

The [resolver tests](../tests/test_jit_transfer_resolver.cpp) pin these output choices.

- For `[{x0 ← stack[0], stack[0] ← x0}]`, expect a save of `x0`, a
  load into `x0` and a store from `saved`. The selected assignment is a load
  and needs only `x0 → saved`.
- For `[{x1 ← x2, x2 ← x1}, {x1 ← x2}, {x1 ← x3, x2 ← x4}]`, the
  second phase restores `x1`. Both final moves are ready. First appearance
  puts `Mov x1 ← x3` before `Mov x2 ← x4`.
- For `[{x1 ← stack[0]}, {x2 ← x1, stack[1] ← x1}]`, expect one load
  followed by a move and a store.
- For the [blocked register example](#breaking-cycles-and-reusing-loads),
  expect a store, one load and a store. Check that the final store reads
  `x0` even though the stack-to-stack assignment appeared first.

### Negative tests for the differential comparator

The [mutation tests](../tests/materializer_differential/test_mutations.py)
change one part of a matching symbolic result. The comparator must detect
the mismatch. A runner failure is insufficient.

| Check | Mutation |
|---|---|
| Branch routing | Swap distinct true and false targets. |
| Helper destination | Redirect a helper's final branch to another existing original block. |
| Block coverage | Add an unreferenced helper with a fresh ID. |
| Copy order | Exchange two distinct copies, even if their effects commute. |
| Cycle breaking | Delete the save while retaining the copy that reads `saved`. |
| Scratch binding | Exchange a scratch role for the other role of the same class. |
| Stack addressing | Change a symbolic stack operand to another valid slot of the same class. |
| Copy placement | Move a copy across an original instruction without changing either instruction. |
| Class coverage | Remove all copies of one class from a helper containing both classes. |
| Branch identity | Change a branch's symbolic instruction ID to another original branch of the same kind. Keep its targets unchanged. |

The [C++ runner tests](../tests/materializer_differential/test_runner.cpp)
also exercise the projection before serialization. They check scratch and
stack decoding, detect incorrect arguments, parameters, conditions and
overlay entries, and ensure incorrect routing survives serialization so
the comparator can see it.

### Integration tests for production adapters

The differential harness supplies a schedule. These tests cover the real
producer and consumers on either side of that boundary.

| Boundary | Evidence |
|---|---|
| Allocation | [Constraint tests](../tests/test_jit_allocation_constraints.cpp) check scratch pairs. [Allocator tests](../tests/test_jit_register_allocator.cpp) cover touching spill intervals, stack kinds, fixed operands, forwarding across splits and duplicate arguments. |
| Projection | [CFG materializer tests](../tests/test_jit_cfg_materializer.cpp) exercise entry and terminal composition, arm order, cancellation on one arm, backedges, scratch bindings, exception entries and copied metadata. [CFG tests](../tests/test_jit_cfg.cpp) check IR legality. |
| Emission | [AArch64 execution tests](../tests/test_aarch64_execution.cpp) cover the bisect regression, branch fusion, fallthrough and spill reuse. An encoding-only graph checks eight exact move, load and store words with empty assignments. |
| Recovery | The [transition tests](../tests/test_aarch64_transition.cpp) place `3.25` in spill slot `-7` and `99.0` in the saved SIMD register. The emitted transition delivers a boxed `3.25` to the interpreter accumulator. |
| Observation | [Observer tests](../tests/test_aarch64_execution.cpp) cover an empty schedule and repeated call arguments. [Printing tests](../tests/test_jit_ir_print.cpp) distinguish a definition's original register from each use's location. |

### Verification record

- The clean [Lean 4.35.0 build and runner tests](../proofs/jit/README.md#build)
  passed. The [audit](../proofs/jit/CloverJIT/Audit.lean) guards 29 claims.
  All use `propext` and 25 also use `Quot.sound`.
- The directed comparison, 26 Python harness tests and all 1,100 exact
  comparisons across [seeds 4200–4204](../proofs/jit/materializer-differential-format.md#recorded-campaign-results)
  passed. Repeating the campaigns after switching to direct CFG block
  traversal reproduced the coverage counts. These are comparisons,
  including the smoke seed. Inputs can repeat.
- Each subsequent C++ simplification passed its focused tests and
  `ninja -C build-debug all check`. The final emitter change passed 101
  focused AArch64 tests including the encoding-only graph.

**Tiering coverage.** With [automatic tiering](callee-owned-frame-convention.md#compiled-entry-and-recovery)
enabled, the [bisect](../tests/python/test_bisect_module.py) and
[textwrap](../tests/python/test_textwrap.py) regressions exercise native
entry. In a Debug run with `--trace-instructions`, both `bisect._right`
and `textwrap._long_word_end` showed 99 interpreted entries before the
first native entry. The interpreter resumed at bytecode offset 3 for
`_right` and 31 or 139 for `_long_word_end`. A passing source test alone
does not establish native execution.
