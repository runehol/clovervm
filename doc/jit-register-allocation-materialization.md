# JIT Register Allocation Materialization

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | The Lean algorithm and proofs, C++ materializer and AArch64 backend integration are complete. |
| Scope | Lowering allocated blocks and assembling the emission CFG from lowered arms |
| Owning layers | Allocation supplies transfers and occurrence assignments. Materialization lowers transfers. Projection builds helpers and binds scratch registers. The emitter looks up original operands and chooses layout. |
| Validated against | [Final verification and proof scope](jit-register-allocation-materialization-implementation.md#53e-verify-the-final-implementation) |
| Supersedes | N/A |

## Materialization contract

The allocator publishes two views of the same `MachineSSA` CFG. Materialization
reads the **transfer schedule**. The emitter uses **occurrence assignments**
to locate each original operand, result and temporary. A split live range
can change locations without changing an instruction or its SSA references.

The allocator must prove that both views implement SSA dataflow and recovery.
The materializer must reproduce the schedule for **any incoming contents**,
even if the allocator overwrites a needed value.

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

| Requests in one phase | Allocator action |
|---|---|
| `{ x2 ← x1, x3 ← x1 }` | Keep both reads |
| `{ x2 ← x1, x2 ← x1 }` | Collapse identical requests |
| `{ x2 ← x1, x2 ← x3 }` or `{ x2 ← x2, x2 ← x1 }` | Resolve the conflict or reject it |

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

This right fold is the specification for both parallel phases and inserted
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
instruction, including an original move, load or store. Never trace an
origin across a control-flow transition. Even a helper branch can use
scratch for [long branches](jit-register-allocation.md).

## Lowering transfers

### Composition

Use the [same right fold](#tracing-a-destination-back-to-its-origin)
to build the sparse parallel transfer consumed by the resolver. Scan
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

def resolve (pending : NormalizedTransfer cls) : List (InsertedCopy cls)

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
Lean and C++ must agree on this order even for commuting copies.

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

In C++, scan the survivors once. Apply the optional substitution before
testing each source. Remember the unique assignment writing `s`, if present, and
whether anyone still reads `s`. Mark that candidate ready at the end
if no reader remains. Lean can use separate linear traversals.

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

## Proof of transfer lowering

Prove two properties independently. The [effect](#common-comparison-type)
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
let `r` be the result of one step. Prove for every program destination
`dst` that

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

Prove the step equality by cases on the [substitution rule](#resolution).

- With `none`, the ready write destroys no pending source.
- For `reuseLoad slot dst`, show that the emitted load into `dst` gives
  every redirected read the original contents of `slot`.
- For `save d`, show that the save precedes the overwrite of `d`. The
  [counting argument](#breaking-cycles-and-reusing-loads) protects
  `saved` and rules out a second substitution. The chosen assignment
  cannot read its own destination because identities are absent.

Reestablish distinct destinations, no identities, accurate
[ready flags](#cached-readiness) and absence of `temporary` as a source.
Each substitution introduces a register outside the remaining destinations.

### Full resolution

Induct on the length of `ps`. The empty list has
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

Prove this in two steps. Composition selects destinations and origins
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

`terminal` abstracts the [zero-successor instructions](../src/jit/cfg_verifier.cpp)
across IR levels. These are `Return`, `BareReturn`, `ResumeInInterpreter` and
`ResumeInInterpreterWithSideExit`. The ID identifies the original operation.
Each can have a `beforeTerminator` sequence and has no exit or edge transfers.
Projection only encounters the kinds admitted by `MachineSSA`.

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
The provenance comparison checks both locations.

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
The pair `(source, arm)` identifies both the helper and its fresh branch
in their respective ID spaces, disjoint from originals. Equal targets
and self-edges require no special handling.

### Arm routing theorem

Prove that `assembleBlock` preserves the body, copies before the terminator,
terminator kind and original instruction ID. Inspect the terminator and
the two copy lists to establish these cases for every arm.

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
will check the C++ builder against these projected results.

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

Today [`allocate_registers`](../src/jit/register_allocator.cpp) calls
materialization internally. Move materialization to the
[backend](../src/jit/aarch64_backend.cpp). The final step **inside**
`allocate_registers` publishes the allocation after `assign_bundles`
succeeds. The backend receives a `PublishedAllocation` on success and
owns it through emission.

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
Publish the exit sequence once and key edge queries by the actual edge,
since two arms can share a target.

[`compose_transfers`](../src/jit/transfer_composition.cpp) takes a register
class and a sequence. It returns one owning vector in the same
[first-destination order](#composition) as Lean.

### Publishing transfers after assignment

Keep `BundleTransferSchedule` internal while [splitting](../src/jit/bundle_splitter.cpp)
can still remap bundle IDs. Publish the schedule once
[`assign_bundles`](../src/jit/register_assigner.cpp) completes assignment,
spilling and [edge reconciliation](../src/jit/allocation_bundles.cpp).
The [caller](../src/jit/register_allocator.cpp) has both the final
assignments and the CFG metadata needed for frame layout.
This preserves the existing liveness, splitting and assignment algorithms.

- The input adapter translates each final
  [`ProgramLocation`](../src/jit/bundle_location_assignments.h) to a
  [`PhysicalLocation`](../src/jit/physical_location.h). Keep registers
  and fixed stack locations unchanged. Resolve each `SpillSlotId` using
  the [shared frame layout](#shared-frame-layout). Carry the register
  class even for stack-to-stack transfers.
- Extend `TransferPhase` with `FixedOperandCopy` after `Regular`. For each
  fixed operand constraint, use the occurrence anchor to find the owning
  instruction and the final covering bundle to find its location after
  the regular phase. Publish a copy from there to the required register.
  The emitter's lookup for that operand returns the required register.
- Present both phases through `before(id)` in execution order. The
  materializer needs neither bundle IDs nor a separate fixup vector.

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

Build [`ResolvedTransferSchedule`](../src/jit/allocation_publication.h)
eagerly during [publication](../src/jit/allocation_publication.cpp). Populate
only points with transfers and finalize the backing storage before
exposing borrowed spans. Queries assemble descriptors without resolving
bundles or computing frame offsets. This requires neither a second bundle
assignment table nor a vector per instruction. Release the internal
bundle schedule once publication and allocator verification are complete.

### Occurrence assignments

Keep the [existing definition and temporary assignments](../src/jit/location_assignments.h)
and add sparse overrides for program-value inputs. The allocator exposes
a read-only lookup on original instructions.

```cpp
class OccurrenceAssignments
{
public:
    PhysicalLocation input(Instruction instruction, size_t operand_index) const;
    PhysicalLocation result(InstructionId original_instruction_id) const;
    PhysicalLocation temporary(InstructionId original_instruction_id,
                               size_t temporary_index) const;
};
```

During publication, compare each input occurrence's effective location
with the result location of the definition named by the operand. A guard
can forward the same live range while defining a new result in a different
register after a split. Using the live range's origin here would disagree
with the fallback lookup. Use the required destination register for a
fixed operand copy. Store an override keyed by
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
[allocator](../src/jit/register_assigner.cpp) can reuse a `SpillSlotId`
across disjoint live ranges. Occurrence lookup and the
[backend's](../src/jit/aarch64_backend.cpp) managed frame spill extent
use the same layout.

Stack equality uses only the signed frame offset, including across
different stack kinds. Preserve the kind for emission. Resolve aliases
before checking destination uniqueness and class consistency. Distinct
cells in one sequence must have distinct offsets. Frame layout is outside
the Lean proof.

### Allocator verification

Extend the [allocator verifier](../src/jit/allocation_verifier.cpp) to
check the same published views consumed by materialization and emission.
Retain the internal bundle and fragment checks. Verify publication
independently by walking from each final fragment to the occurrences it
covers. Derive spill offsets from the original CFG's frame metadata and
fixed input locations from the instruction constraints. Compare the
published queries at every legal CFG point and account for every stored
point, including those the builder would never query.

- Account for every native transfer and fixed operand constraint at its
  owning point. Reject orphaned entries, including transfers before
  missing instructions and exits on `terminal` instructions. Check
  resolved endpoints against the final assignments and each fixed
  operand's effective location against its required register.
- Require unique destinations within each published phase after resolving
  aliases. Check class agreement and exclude reserved scratch registers
  from program assignments and transfer endpoints.
- Compare the published lookup with the effective assignment of every
  instruction occurrence, including inputs that use the definition fallback.
- Check stack slot classes before composition using the same
  [sequence boundaries](#uninterrupted-transfer-sequences) as the
  materializer. Check entry together with the first instruction or lone
  terminator, and exit together with each outgoing arm separately.

## C++ projection

### Input and output adapters

The block algorithm takes two adapters. It treats original instruction
IDs and targets as opaque identities. Only the output adapter sees the
identities allocated for the new CFG.

```cpp
template<typename Input, typename Output>
void materialize_block(const Input &input, Output &output);

template<typename Target>
struct AllocatedEdge
{
    Target original_target;
    TransferSequence transfers;
};

template<typename Target>
struct LoweredArm
{
    Target original_target;
    Copies copies;

    bool needs_helper() const;
};
```

Production can use `const Block *` for `Target`. Focused tests can use
integers and a recording output adapter. Differential tests exercise
the production builder.

#### Input view

```cpp
template<TransferSchedule Schedule>
class AllocatedBlockView
{
public:
    AllocatedBlockView(const Block &block, const Schedule &schedule);

    TransferSequence entry() const;
    std::span<const InstructionId> body() const;
    TransferSequence before(InstructionId original_instruction_id) const;
    InstructionId terminator() const;
    TransferSequence exit() const;
    auto edges() const;
};
```

Borrow the block and schedule. Split the [original ID list](../src/jit/control_flow_graph.h)
at its last instruction, the terminator guaranteed by the
[CFG verifier](../src/jit/cfg_verifier.cpp). Return zero, one or two
`AllocatedEdge` values in [successor order](../src/jit/instruction.cpp),
looking up transfers by the original edge even when targets coincide.

The algorithm combines entry with the first `before`, querying each
instruction exactly once including the terminator. For a branch, read
exit once and combine it separately with each arm's transfers. Lower
each combined sequence per class. A lowered arm needs a helper exactly
when either copy list is nonempty.

#### Output builder

The driver binds the builder to one rebuilt block at a time in source
order. Its interface for a given `Target` is

```cpp
void emit_original(InstructionId original_instruction_id,
                   const Copies &before);
void emit_terminal(InstructionId original_instruction_id,
                   const Copies &before);
void emit_unconditional_branch(InstructionId original_instruction_id,
                               const Copies &before,
                               const LoweredArm<Target> &edge);
void emit_conditional_branch(InstructionId original_instruction_id,
                             const Copies &before,
                             const LoweredArm<Target> &true_edge,
                             const LoweredArm<Target> &false_edge);
```

The driver creates all rebuilt original blocks before lowering any
body. The builder looks up each `original_target` in that mapping,
routing through a fresh helper if needed. It uses
`original_instruction_id` to reuse an instruction or recover the branch
and record its replacement in the [overlay](#instruction-id-overlay).
The algorithm never receives a rebuilt ID or constructs an intermediate CFG.

### Assembling the emission CFG

Always build a fresh [`ControlFlowGraph`](../src/jit/control_flow_graph.h)
at `IRLevel::Machine`. Empty schedules and fully cancelled transfers
still yield a new CFG, with no inserted copies or helpers. Keep the
`MachineSSA` graph intact. Both graphs share the session's
[`CompilationStorage`](../src/jit/compilation_storage.h).

Preserve source order and map normal and exception entries to the
rebuilt blocks. Apply the [arm routing rules](#arm-routing-theorem), appending
helpers in source order, true arm before false. At each position emit
GPR copies then SIMD copies. The [slot class guarantee](#uninterrupted-transfer-sequences)
keeps the lists disjoint.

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

Use the [graph builder](../src/jit/graph_builder.cpp) to copy the optional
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

Extend the [IR level masks](../src/jit/instruction.h) to admit the reused
instructions and side-exit regions at `Machine`. Add three
`Machine`-only instructions corresponding to `InsertedCopy`.

| Instruction | Destination attribute | Source attribute |
|---|---|---|
| `RegisterMove` | `PhysicalRegister` | `PhysicalRegister` of the same class |
| `RegisterLoadStack` | `PhysicalRegister` | `StackLocation` |
| `RegisterStoreStack` | `StackLocation` | `PhysicalRegister` |

Use [typed instruction attributes](../src/jit/instruction.h) for both
endpoints. Encode register class and number in one 32-bit word and stack
kind and signed frame offset in two words. Declare the two-word stack
attribute **first** for both loads and stores to meet the eight-byte
alignment check. Both forms then fit in three inline slots. The table
shows dataflow direction independently of storage order.

The emitter selects the encoding from the register class. All three
instructions have `MachineState` effects and encode `None` for both result
class and representation. They have no `ProgramValueRef` inputs or
occurrence lookups. A same-register move is legal even though the
resolver eliminates identities. The [SSA moves](../src/jit/instruction.def)
`Mov`, `MovF64` and `MovPointer` still define values. Materialization treats
them as opaque original instructions and the emitter looks up their operands
and results. Only the explicit Machine copies perform stack transfers.

[Graph publication](../src/jit/graph_builder.cpp) runs the
[CFG verifier](../src/jit/cfg_verifier.cpp). Preserve structural checks,
block-local definition availability, operand representation checks and
side-exit verification. In a `Machine` CFG, check reused side-exit
parameters and instructions against `MachineSSA` legality. The three new
copy kinds belong only in block bodies. Recovery reads the location
bound at the exit and performs conversions such as `BoxF64` in the
[transition program](../src/jit/transition_program_emitter.cpp).

Verify the new copy attributes. Check that each edge argument names an
available definition in its source block. Only `Machine` skips argument
count and representation matching against target parameters.
The projection tests check exact preservation against the source CFG.
Update [emitter dispatch](../src/jit/aarch64_cfg_emitter.cpp) for the
new level and copy kinds.

## Emitter responsibilities

Pass the instruction being emitted and the operand index to the effective
[occurrence lookup](#occurrence-assignments). For rebuilt branches the
[ID overlay](#instruction-id-overlay) supplies the original ID for the
override key. The fallback can read the condition directly from the rebuilt
instruction because its operand and index are unchanged. Inserted copies
carry their own locations.

| Emitter request | Lookup key |
|---|---|
| Input | Original instruction ID and operand index |
| Result | Original instruction ID |
| Temporary | Original instruction ID and temporary index |
| Fixed clobber | Register named directly by the backend |

Resolve each temporary before treating its assigned location as clobbered.

### Comparison and branch fusion

The emitter chooses layout independently of storage order and block IDs.
It can omit an unconditional branch to the next block, including a helper.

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

Once the assignment adapter is available, walk the emission CFG once in
block storage and instruction order. For every side-exit owner, including
a terminal, resolve each recovery operand by its index on that instruction.
Convert it to the [AArch64 saved-state location](../src/jit/aarch64_transition.cpp).
Preserve argument order and duplicates. Intern by region ID and the entire
location sequence, assigning dense IDs in first-occurrence order. Record
one mapping per owner, including owners with zero recovery arguments.
Discard the interning index after construction.

Build the immutable table once before the [emitter](../src/jit/aarch64_cfg_emitter.cpp)
tries near literal pools. Reuse it if emission retries with far addressing.
Each assembly attempt allocates its own label per binding ID. Use those
IDs for three decisions:

- Branch to the label for the owning instruction's binding.
- Combine adjacent inline tag guards only when their `MaskedEqual` class
  checks match and their binding IDs agree. The checked values may
  occupy different registers.
- Emit one [transition program](../src/jit/transition_program_emitter.cpp)
  per binding in ID order. Check the argument count against the region
  parameters and use the binding's locations directly.

This keeps label lifetimes local to the assembler and gives sharing, guard
fusion and recovery a single source of truth.

## Compilation observer

The [backend](../src/jit/aarch64_backend.cpp) exposes both stages through
the optional [`JitCompilationObserver`](../src/jit/jit_compiler.h).
During migration, both paths report MachineSSA before allocation. Only
the rebuilt path produces Machine IR. Selecting an observer leaves the
choice of materializer unchanged.

| Callback | When | Read-only inputs |
|---|---|---|
| `on_machine_ssa_ir` | After MachineSSA lowering and link register preservation, before allocation | Original `MachineSSA` CFG |
| `on_machine_ir` | After projection and verification, before emission | Published `Machine` CFG and effective occurrence assignments |

Pass the same occurrence lookup view used by the emitter, including
[branch ID translation](#instruction-id-overlay). The observer can query
a condition using its rebuilt branch ID. Both inputs are borrowed for
the duration of the callback.

Show both stages in [`clovervm-jit-dump`](../src/cli/jit_dump.cpp).
Annotate original operands in the materialized dump with their assigned
locations. Read inserted copies directly from their location attributes.

## Checking Lean and C++ correspondence

### Differential tests for the materializer

Follow the [GC verification approach](../proofs/gc/README.md). Both
runners read the same [allocated CFG fixture](../proofs/jit/materializer-differential-format.md#input)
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

Use [Hypothesis campaigns](../tests/gc_differential/campaign.py) alongside
fixed regressions. Vary the phase count independently at all four points.
Retain the input and both runner results on a mismatch or runner failure.

| Case | What to exercise |
|---|---|
| Placement | Terminator-only blocks, self-edges, shared successors, equal targets with different moves, cancellation on one arm |
| Composition | Duplicate arguments, cancelling swaps and fan-out after a swap |
| Readiness | A register blocked by a store, multiple readers and a load redirect that frees a write to the same slot |
| Scratch | Disjoint cycles, a stack source shared with a cycle and a stack swap using both scratch roles |
| Classes | Both classes on one edge, consistent slot classes within each sequence and reuse after an opaque instruction |

Pin these output choices with hand-written examples.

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

For each row, mutate one field or sequence in an otherwise matching
symbolic C++ result. Keep the fixture and Lean result fixed. Require the comparator
itself to reject the mutation. A runner failure is insufficient.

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

Separately test the C++ projection before serialization. Corrupt a branch
overlay entry, change a condition, add an edge argument or alter a retained
parameter ID and require rejection. Change a concrete stack kind or signed
offset and require rejection for an unmapped pair or a different symbolic
slot for another valid pair. Exercise both scratch roles in each class.

### Integration tests for production adapters

The differential harness starts at the published schedule. Exercise the
remaining boundaries with real allocations and the production emitter.

#### Allocation

- Check [scratch pair construction](../tests/test_jit_allocation_constraints.cpp)
  and missing class definitions before allocation. Keep the successful
  [all-stack cycle](../tests/test_jit_transfer_resolver.cpp) as a resolver test.
- Reject cross-class reuse of a slot between exit and edge. Accept reuse
  after an opaque instruction and on mutually exclusive arms compatible
  with the common exit sequence.
- Exercise an empty override table, a fallback with unrelated overrides,
  and two uses of one value at distinct operand indices with different
  effective registers. Cover both inline and indirect operands.
- Inspect both phases of a [spill at a call](../tests/test_jit_register_allocator.cpp).
  Check the spill slot, the fixed copy's source and the call operand's
  effective register. Verify that composition forwards the incoming
  register and preserves later assignments.

#### Projection

- Reapply the differential routing and copy checks to real allocations.
  Cover unconditional branches, self-edges, equal targets with distinct
  edge queries and cancellation on one arm. Preserve block order and map
  normal and exception entries to their rebuilt counterparts.
- Check both present and absent `bytecode_state_order`. Exercise side-exit
  emission using the copied order. Use an edge whose source and target
  have different loop depths and check that both rebuilt blocks retain
  their own depths while the helper inherits the source depth.
- For empty and fully cancelling schedules, require a fresh `Machine`
  CFG with rebuilt branches, no helpers and no inserted copies. Preserve
  original copy instructions.
- Check that entry and terminator sequences run once in order in a
  terminator-only block. Check ID preservation and absence of helpers
  for `terminal`. Keep the four zero-successor cases in the logical tests.
- Verify `MachineSSA` still enforces SSA and rejects explicit location copies.
  Check original parameter IDs and order, preserved outgoing arguments
  and parameterless helpers with empty outgoing argument lists. Exercise
  direct and helper edges into parameterized blocks. Verify `Machine`
  rejects missing local definitions, incompatible instruction operands
  and malformed copy attributes.
  Check scratch bindings, attribute round trips and inline storage.

#### Emission

- Check the rebuilt condition's location against its original occurrence.
  Check identity lookup for reused instructions, including returns.
  Follow only rebuilt edges while preserving the original SSA arguments
  and shared side-exit regions.
- Exercise duplicate arguments and spill splitting through emission.
  Check each occurrence's location, the destinations reached on each
  arm and agreement on frame offsets after slot reuse.

#### Observation

- Check callback order and graph levels, including an empty schedule.
  Verify that the materialized observer resolves a rebuilt branch's
  condition and distinguishes two uses of one value in different locations.
- Move [execution tests](../tests/test_aarch64_execution.cpp) that inspect
  inserted moves or helpers to `on_machine_ir`. Count `RegisterMove`
  separately from original SSA moves. Keep checks of pre-allocation
  instruction selection on `on_machine_ssa_ir`.
