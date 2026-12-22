# JIT Register Allocation Materialization

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Implemented for GPR64 and SIMD64 |
| Scope | Lowering scheduled transfers to Machine CFGs for JIT emission |
| Owning layers | The allocator supplies assignments and transfers. The materializer lowers transfers and projects the CFG. The emitter consumes the result. |
| Validated against | `e6bd52e3`, 2026-12-22. See the [verification record](#verification-record). |
| Supersedes | [Allocation materialization script](jit-allocation-materialization-script.md) and the post-allocation rewrite in [JIT register allocation](jit-register-allocation.md) |

The [AArch64 backend](../src/jit/aarch64_backend.cpp) and the C++
[differential runner](../tests/materializer_differential/runner.cpp)
use the same [mixed resolver](../src/jit/materializer_resolver.cpp).
The [verification record](#verification-record) covers the proof and
production checks. The [completed plan](jit-materializer-cross-class-implementation.md)
records the migration from the per-class implementation.

## Why resolve transfers across register classes?

At a transfer boundary one value can leave a stack cell as another takes
its place. Every source in this parallel phase reads the incoming state.

```text
{ d0 ← stack[0], stack[0] ← x1, x2 ← stack[1], stack[1] ← d3 }
```

Running GPR transfers first destroys the input to `d0`. Running SIMD
transfers first destroys the input to `x2`. One resolver sees both
dependencies and emits the two loads before the stores.

**A transfer preserves the value’s type. Storage can change occupants.**
On AArch64, the target derives the register class and copy width from
`AllocationType`. The allocator [defines interference](#storage-and-interference)
and guarantees that distinct program storage identities in each
uninterrupted sequence have disjoint footprints. The resolver can
therefore use equality for all dependencies.

The [current allocator](#shared-frame-layout) keeps its spill policy.
The revised contract allows a future allocator to reuse whole slots at
touching live-range boundaries.

Transfer examples use [AArch64 access names](#aarch64-differential-notation).
`stack[i]` denotes a slot accessed at the transfer’s type.

| Design question | Where to start |
|---|---|
| What reaches the emitter? | [Production path](#production-path) and [C++ projection](#c-projection) |
| Which schedules are legal? | [Transfer model](#transfer-model), [typing](#typing-the-schedule) and [placement](#uninterrupted-transfer-sequences) |
| How are copies selected? | [Composition and resolution](#lowering-transfers) |
| What must Lean prove? | [Sequence obligations](#proof-of-transfer-lowering), [block theorem](#block-theorem) and [CFG theorem](#cfg-theorem) |
| How do we check C++? | [Differential and integration tests](#checking-lean-and-c-correspondence) |

## Production path

The [AArch64 backend](../src/jit/aarch64_backend.cpp) uses one path for every
compilation. A split changes where an operand is read. It does not require
a new SSA definition for each move.

![AArch64 JIT data flow. The transfer schedule feeds the Machine CFG builder. Occurrence assignments reach emission through the rebuilt branch ID overlay.](jit-register-allocation-materialization.svg)

The materializer takes the original graph, transfer schedule and typed
scratch pairs. The dashed path carries [occurrence assignments](#occurrence-assignments)
directly to emission.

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

The [Lean model](../proofs/jit/README.md) starts with a valid schedule
and [safe scratch pairs](#scratch-contract). Allocation owns SSA dataflow,
timing and recovery. Materialization must faithfully execute the schedule,
even if allocation chose the wrong value to move.

Joint lowering gives three guarantees at each uninterrupted position.

| Guarantee | What the emitted copies must do |
|---|---|
| [Correctness](#full-resolution) | Preserve every program origin and accept every legal input typing. |
| [Optimality](#optimality-of-joint-lowering) | Require only incoming values needed by the final effect. |
| [Minimal program writes](#minimal-program-writes) | Write each changed program cell once and leave all others untouched. |

The [joint verifier](#correctness-of-the-joint-verifier) checks these
properties on any candidate copy list. It does not prescribe a copy
order or minimize loads. The graph transformation preserves the context
in which each list runs.

| Stage | Lean operation | What must be preserved |
|---|---|---|
| [Placement](#transfer-placement) | `schedule b` | Every phase in execution order at each instruction and arm |
| [Lowering](#lowering-transfers) | `Block.map lowerSequence` | Instructions, targets, values and types. Only scratch locations may be introduced. |
| [Assembly](#assembling-outgoing-arms) | `assembleBlock` | Each arm's copies and original target, via at most one helper |

A Lean `MaterializedBlock` carries copies on edges. After assembly,
[differential tests](#differential-tests-for-the-materializer) compare
the projected [CFG](#mapping-over-the-cfg) with C++ [`IRLevel::Machine`](#assembling-the-emission-cfg).
Lean sketches omit some bodies, proofs and deriving clauses.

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

### Registers and locations

A bundle’s `AllocationType` determines the register class and data width
of its value. Splitting a live range and transferring the value preserve
that type. A conversion requires an opaque compute instruction that starts
a new live range. The generic materializer needs only equality on
allocation types. The [AArch64 target](#aarch64-instantiation)
interprets them for allocation and emission.

[Target](../proofs/jit/CloverJIT/Transfer.lean) bundles the allocation type,
opaque access families, storage types, decidable equalities and storage
projections. Scratch bindings and interference remain separate. The
sketches below leave the target parameter implicit.

A transfer can name only program locations. An inserted copy can also name either
scratch role at the copy’s type. No constructor converts a storage identity
back into a program access or changes the type of an existing access.

```lean
variable {AllocationType : Type} [DecidableEq AllocationType]

inductive ProgramLocation (ty : AllocationType) where
  | reg (access : ProgramRegisterAccess ty)
  | stack (access : StackAccess ty)

inductive RegisterAccess (ty : AllocationType) where
  | program (r : ProgramRegisterAccess ty)
  | saved
  | temporary
```

### Storage and interference

The target supplies `ProgramStorage` for program registers and stack
cells, and `ScratchStorage` for reserved registers. Each has decidable
equality. Lean combines them in a sum type.

```lean
inductive AnyStorage (T : Target) where
  | program (p : T.ProgramStorage)
  | scratch (s : T.ScratchStorage)
  deriving DecidableEq
```

Pattern matching identifies program destinations and recovers their
keys directly. The verifier ignores scratch destinations when comparing
final effects and counting program writes. It keeps scratch origins
visible. The constructors distinguish logical identities. The target
must still rule out physical aliases between the two categories.

Within an allocation type, lookup and substitution match accesses by storage
identity. Target metadata such as stack kind can travel with an operand
without affecting the match. A storage match alone never authorizes
retyping.

The allocator supplies `interferes`. It covers every machine alias,
including scratch aliases. The proof assumes reflexivity, so
noninterference implies distinct storage identities.
For each uninterrupted sequence the allocator checks every program
source and destination, including identities and discarded writes.

```lean
abbrev Interference := AnyStorage → AnyStorage → Prop

def CompatibleOn {L : Type} (interferes : Interference)
    (storage : L → AnyStorage) (uses : L → Prop) : Prop :=
  ∀ a b, uses a → uses b → interferes (storage a) (storage b) →
    storage a = storage b

def CompatibleStorage (interferes : Interference)
    (uses : ProgramStorage → Prop) : Prop :=
  CompatibleOn interferes .program uses
```

This gives the resolver a single dependency test, storage equality.
The [target’s footprint model](#aarch64-instantiation) is one way for the
allocator to establish this condition.

**Live-through values.** The allocator must also preserve values that
remain live across the sequence without appearing in it. For example,
a four-byte store at offset zero would corrupt an unrelated live
eight-byte value at the same offset. `CompatibleStorage` sees only the
four-byte access if the larger cell is absent from the transfers.
The allocator must rule out that overlap using live ranges and physical
footprints. The [value theorem](#value-equivalence) compares abstract
storage identities. It cannot establish that distinct identities occupy
disjoint bytes on the machine. Live-through values need no extra entries
in the transfer schedule.

### Scratch contract

The target binds each scratch role to a register storage identity for
each allocation type. The allocator checks these bindings across all types,
including types absent from the current sequence.

```lean
structure Scratch where
  saved     : AllocationType → ScratchStorage
  temporary : AllocationType → ScratchStorage

def RegisterAccess.storage (scratch : Scratch) {ty : AllocationType} :
    RegisterAccess ty → AnyStorage
  | .program r => .program r.storage
  | .saved     => .scratch (scratch.saved ty)
  | .temporary => .scratch (scratch.temporary ty)

structure ScratchSafe (interferes : Interference) (scratch : Scratch) : Prop where
  savedProgram : ∀ ty (p : ProgramStorage),
    ¬ interferes (.scratch (scratch.saved ty)) (.program p)
  temporaryProgram : ∀ ty (p : ProgramStorage),
    ¬ interferes (.scratch (scratch.temporary ty)) (.program p)
  savedTemporary : ∀ t u,
    ¬ interferes (.scratch (scratch.saved t)) (.scratch (scratch.temporary u))
  savedCompatible : CompatibleOn interferes
    (fun t => .scratch (scratch.saved t)) (fun _ => True)
  temporaryCompatible : CompatibleOn interferes
    (fun t => .scratch (scratch.temporary t)) (fun _ => True)
```

The program domain excludes reserved registers and includes program
storage untouched by the sequence. A scratch write must also preserve
values held there. Saved and temporary registers must remain disjoint
because a [stack copy can run with a live save](#breaking-cycles-and-reusing-loads).

Within each role the same rule applies as for program storage. Interfering
accesses must share a storage identity. For example, a save to `w16`
overwrites a previous save to `x16` in the model. Distinct identities
with overlapping footprints would hide the clobber from provenance.
The rule keeps storage equality sound even if a future resolver keeps
several saves live at once.

The resolver emits symbolic roles and compares program storage for
dependencies. Only the allocator and its verifier compute interference.
The trace projection resolves roles through `scratch`. The proof assumes
`ScratchSafe` and reflexive interference. The allocator must reserve
scratch across the whole program, including values live through a
sequence without appearing in it.

The [fixture target](../proofs/jit/CloverJIT/MaterializerDifferential/Target.lean)
keeps scratch symbolic. Its program register domain includes every
`Fin 64` index, including the configured scratch indices. The
[decoder](../proofs/jit/CloverJIT/MaterializerDifferential/Format.lean)
rejects reserved registers in explicit operands. That check cannot
establish physical `ScratchSafe` over the full fixture domain or account
for untouched live values. Subsequent sketches leave target parameters
implicit.

### Parallel transfers

Each parallel phase reads its sources simultaneously. Omitted destinations
retain their contents. An ordered list of phases forms one sequence.

```lean
structure Transfer where
  ty  : AllocationType
  dst : ProgramLocation ty
  src : ProgramLocation ty

structure ParallelTransfer where
  assignments : List Transfer
  unique : (assignments.map (·.dst.storage)).Nodup

abbrev Sequence := List ParallelTransfer
```

The [allocator’s bundles](../src/jit/allocation_problem.h) supply each
transfer’s type, including stack-to-stack copies. A phase may mix types
and read a source repeatedly. The [publication verifier](../src/jit/allocation_verifier.cpp)
rejects duplicate destination storage even for identical writes or
self-copies. A later phase may write that storage again.

### Inserted copies

The operands determine the allocation type of each inserted copy.

```lean
inductive InsertedCopy where
  | mov {ty : AllocationType} (dst src : RegisterAccess ty)
  | loadStack {ty : AllocationType}
      (dst : RegisterAccess ty) (src : StackAccess ty)
  | storeStack {ty : AllocationType}
      (dst : StackAccess ty) (src : RegisterAccess ty)

abbrev Copies := List InsertedCopy
```

The shared type index requires both operands to have the same type.
A stack copy loads and stores through `.temporary` at the copied type.
A cycle save uses `.saved` at the reader’s type. These are the only
scratch operands an inserted copy can name.

## Transfer semantics

View a schedule and its lowering as sequences of typed parallel phases.
Composition compresses many phases into one. Resolution expands that phase
into a sequence with one move, load or store per phase.

```text
scheduled phases  →  one normalized phase  →  singleton phases
                   compose                  resolve
```

Keep the specialized types for construction. Project them into `Trace`
for all semantic reasoning. Storage identity determines dependencies,
and the allocation type determines legal reads. The trace needs no register
or stack constructors, addressing metadata or readiness flags.

```lean
structure TraceAssignment where
  ty  : AllocationType
  dst : AnyStorage
  src : AnyStorage

structure TracePhase where
  assignments : List TraceAssignment
  unique : (assignments.map (·.dst)).Nodup

abbrev Trace := List TracePhase

def ofPhase (p : ParallelTransfer) : TracePhase
def ofSchedule (s : Sequence) : Trace := s.map ofPhase
def ofCopy (c : InsertedCopy) : TracePhase
def ofCopies (cs : Copies) : Trace := cs.map ofCopy
```

`ofPhase` preserves simultaneous assignments. Injectivity of the
`.program` constructor preserves destination uniqueness. `ofCopy`
produces a singleton phase and retains scratch accesses. The resolver’s
[pending list](#one-resolver-step) projects to one parallel phase whose
sources can include a live save. Lowering need never construct a trace.

[Backwards lookup](#tracing-a-destination-back-to-its-origin) specifies
the origin of one final destination. [Forward symbolic execution](#inferring-allocation-types)
computes all origins and the minimum incoming typing in one pass.

### Tracing a destination back to its origin

A lookup follows exactly one assignment. If the phase leaves the queried
location untouched, its origin is the location itself.

```lean
def lookup (phase : TracePhase) (loc : AnyStorage) : AnyStorage :=
  match phase.assignments.find? (fun a => decide (a.dst = loc)) with
  | some a => a.src
  | none   => loc

def origin (t : Trace) (dst : AnyStorage) : AnyStorage :=
  t.foldr lookup dst
```

For phases `[p, q]` in execution order, the [right fold](../proofs/jit/CloverJIT/TransferEffect.lean)
computes `lookup p (lookup q dst)`. The empty list gives identity.

### Interpreting inserted copies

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
can be invisible to provenance. The [typing proof](#type-preservation)
still checks every read.

### Common comparison type

Provenance follows storage identities directly, ignoring the type field.

```lean
abbrev TransferEffect := ProgramStorage → AnyStorage

def effect (t : Trace) : TransferEffect :=
  fun dst => origin t (.program dst)

def scheduledEffect (s : Sequence) := effect (ofSchedule s)
def copyEffect (copies : Copies) := effect (ofCopies copies)
```

Only program destinations are observable. A pending suffix can trace one
back to an incoming scratch register. A complete schedule can only have
program origins, so its lowering must have program origins too.

Keep the backwards fold independent of allocation types. In isolation,
it would accept `mov w1, w2` for a requested `x1 ← x2`. The
[type-preservation theorem](#type-preservation) rejects that substitution
because the incoming value in register 2 has type GPR64.

### Execution and provenance

Define forward execution on arbitrary abstract values independently
of the backwards lookup. A phase reads every source from the same
snapshot, even when a previous write in that phase targeted the source.
The next phase sees the completed writes.

```lean
def executePhase {V : Type} (before : AnyStorage → V)
    (p : TracePhase) : AnyStorage → V :=
  p.assignments.foldl (fun after a loc =>
    if loc = a.dst then before a.src else after loc) before

def execute {V : Type} (before : AnyStorage → V) (t : Trace) : AnyStorage → V :=
  t.foldl executePhase before

theorem execute_eq_origin {V : Type} (before : AnyStorage → V)
    (t : Trace) (dst : AnyStorage) :
    execute before t dst = before (origin t dst)
```

First prove the single-phase case by distinguishing an untouched
destination from its unique writer. Then induct on the phase list.
`TracePhase.unique` covers every projection. The theorem requires no
equality on values and allows distinct origins to hold equal values.

### Typing the schedule

Use the same `execute` function with `V := Option AllocationType`.
A legal read sees `some ty` matching its declared type. The transfer
copies that entry to its destination. `none` means the cell cannot be
read yet. The proof and verifier track types. The resolver needs no
typing state.

```lean
abbrev Typing := AnyStorage → Option AllocationType

def PhaseReads (σ : Typing) (p : TracePhase) : Prop :=
  ∀ a ∈ p.assignments, σ a.src = some a.ty

def TraceReads (σ : Typing) : Trace → Prop
  | [] => True
  | p :: rest => PhaseReads σ p ∧ TraceReads (executePhase σ p) rest
```

A trace is type-consistent if some incoming typing makes every read
legal. Apply the same definition to a schedule through its projection.
The allocator also checks storage compatibility at each
[scheduled position](#uninterrupted-transfer-sequences).

```lean
def TypeConsistentTrace (t : Trace) : Prop :=
  ∃ σ : Typing, TraceReads σ t

def MentionsStorage (t : Trace) (loc : AnyStorage) : Prop :=
  ∃ p ∈ t, ∃ a ∈ p.assignments, a.src = loc ∨ a.dst = loc

def Mentions (t : Trace) (p : ProgramStorage) := MentionsStorage t (.program p)

def TypeConsistent (phases : Sequence) : Prop :=
  TypeConsistentTrace (ofSchedule phases)

def ValidSequence (interferes : Interference) (phases : Sequence) : Prop :=
  TypeConsistent phases ∧ CompatibleStorage interferes (Mentions (ofSchedule phases))
```

The allocator can supply a witness directly from its live ranges.
Lowering must work for **every** admissible witness.

## Sequence refinement

A refinement preserves the incoming origin of each program destination.
The input must admit at least one typing, and **every** typing that admits
the input must also admit the output.

```lean
def Refines (input output : Trace) : Prop :=
  effect input = effect output ∧
  TypeConsistentTrace input ∧
  ∀ σ, TraceReads σ input → TraceReads σ output
```

The input witness rules out vacuous refinement and also witnesses
output consistency. Passing that witness through read preservation
gives the next lowering stage its precondition.

```lean
theorem Refines.consistent {a b : Trace} (h : Refines a b) :
    TypeConsistentTrace b := by
  obtain ⟨σ, reads⟩ := h.2.1
  exact ⟨σ, h.2.2 σ reads⟩
```

| Rule | What it permits |
|---|---|
| [`values` and `types`](#value-equivalence) | Compare final program state and check every intermediate read |
| [`trans`](#refining-a-suffix) | Chain refinements |
| [`prepend` and `continue`](#refining-a-suffix) | Refine a suffix, even with a live save |
| [`append`](#appending-a-scratch-independent-continuation) | Refine a prefix when the continuation needs no incoming scratch |

### Value equivalence

Apply [`execute_eq_origin`](#execution-and-provenance) to the equal
effects of any refinement. Use a common initial state, including any live
scratch values. For a complete schedule, incoming scratch contents can
vary independently because every observed origin is program storage.

```lean
theorem Refines.values {input output : Trace} (h : Refines input output)
    {V : Type} (before : AnyStorage → V) (dst : ProgramStorage) :
    execute before input (.program dst) = execute before output (.program dst)
```

### Type preservation

Checking output consistency alone could accept a wrong type on the first
read. Refinement checks the output under the same incoming typing.

```lean
theorem Refines.types {input output : Trace} (h : Refines input output)
    (σ : Typing) (reads : TraceReads σ input) :
    TraceReads σ output ∧
      ∀ p : ProgramStorage, execute σ input (.program p) = execute σ output (.program p)
```

The last clause of `Refines` gives read legality, including reads whose
results are overwritten. Final type equality follows from
`h.values (V := Option AllocationType) σ p`. Final scratch types remain
unobserved.

### Refining a suffix

```lean
theorem Refines.trans {a b c : Trace} :
    Refines a b → Refines b c → Refines a c

theorem Refines.prepend {a b : Trace} (h : Refines a b) (prefix : Trace)
    (valid : TypeConsistentTrace (prefix ++ a)) :
    Refines (prefix ++ a) (prefix ++ b)
```

Transitivity chains effect equalities and read implications, keeping the
first input witness. To prepend a prefix, split the backwards fold.

```lean
origin (prefix ++ a) loc = origin prefix (origin a loc)
```

For each program destination, both suffixes give the prefix the same
origin to trace, even when that origin is scratch. Any typing admitting
`prefix ++ a` leaves `a` readable after the prefix, hence `b` too.

A resolver step already establishes validity for its output. Use that
witness to prepend the emitted copies to the recursive refinement.

```lean
theorem Refines.continue {a prefix b c : Trace}
    (step : Refines a (prefix ++ b)) (rest : Refines b c) :
    Refines a (prefix ++ c) :=
  step.trans (rest.prepend prefix step.consistent)
```

### Appending a scratch-independent continuation

`[saved ← x1]` refines to the empty trace, but appending `[x2 ← saved]`
exposes the missing save. Appending is safe if the continuation admits
one execution starting with untyped scratch. It can use scratch that
it initializes itself.

```lean
def ScratchUntyped (σ : Typing) : Prop :=
  ∀ s : ScratchStorage, σ (.scratch s) = none

def ScratchIndependent (c : Trace) : Prop :=
  ∃ σ : Typing, ScratchUntyped σ ∧ TraceReads σ c

theorem ScratchIndependent.reads {c : Trace} (h : ScratchIndependent c)
    {σ τ : Typing} (reads : TraceReads σ c)
    (agree : ∀ p : ProgramStorage, σ (.program p) = τ (.program p)) :
    TraceReads τ c
```

In the witness, every read traces back through the preceding phases
to a typed input, necessarily program storage. By [execution by origin](#execution-and-provenance),
typings that agree on program storage therefore agree at every read.

```lean
theorem Refines.append {a b c : Trace} (h : Refines a b)
    (independent : ScratchIndependent c)
    (valid : TypeConsistentTrace (a ++ c)) :
    Refines (a ++ c) (b ++ c)
```

By [type preservation](#type-preservation), the prefixes leave identical
program typings. Apply `independent.reads` to run `c` after either prefix.
In the witness, every written program cell ends typed, so its origin is
program storage. Untouched program cells trace to themselves. The backwards
fold over `c` therefore queries the prefixes only where their effects agree.

A type-consistent schedule uses only program operands. Clearing scratch
in its witness therefore preserves legality. Every refinement accepts
this same witness, so scratch independence carries through lowering.

## Checking refinement by inference

### Inferring allocation types

One forward pass computes the final origins and the minimum incoming
typing. Both maps use storage identities as keys.

| Map | Meaning | Missing key |
|---|---|---|
| `origins` | Which incoming cell supplied the current value? | The cell itself |
| `requirements` | At which type was that incoming value read? | No demand |

```lean
def Extends (σ required : Typing) : Prop :=
  ∀ loc ty, required loc = some ty → σ loc = some ty

structure SymbolicState where
  origins      : AnyStorage → AnyStorage
  requirements : Typing

def symbolicStep (s : SymbolicState) (p : TracePhase) : Option SymbolicState := do
  let r ← collectRequirements s.requirements s.origins p
  return ⟨executePhase s.origins p, r⟩

def summarize (t : Trace) : Option SymbolicState :=
  t.foldlM symbolicStep ⟨id, fun _ => none⟩

def inferTypes (t : Trace) : Option Typing :=
  (summarize t).map (·.requirements)
```

For each assignment `a`, require `a.ty` at `s.origins a.src`. Insert
a missing demand, accept a matching demand and reject a conflict.
Include self-copies and discarded reads. All sources see the pre-phase
origins. [`executePhase`](#execution-and-provenance) updates origins
simultaneously. Requirements only accumulate.

```text
Phase 1                 Phase 2       Origin read in phase 2   Demands
{ w1 ← w2 }             { x3 ← x1 }   register 2                conflict
{ w3 ← w1, x1 ← x2 }    { x4 ← x1 }   register 2                w1, x2
```

The first trace requires the incoming value in register 2 at two widths.
The second reads the old 32-bit value in register 1 before replacing it
with the 64-bit value from register 2. The final read repeats the demand
on register 2.

### Sparse origins for execution

Keep `SymbolicState.origins` functional for proofs. Execute input schedules
and output copies with a sparse list keyed by storage identity. Start
with the empty list. Keys are unique and no entry maps a cell to itself.

```lean
structure Origins where
  entries : List (AnyStorage × AnyStorage)
  unique  : (entries.map Prod.fst).Nodup
  changed : ∀ e ∈ entries, e.1 ≠ e.2

def Origins.empty : Origins := ⟨[], by simp, by simp⟩

def Origins.lookup (m : Origins) (p : AnyStorage) : AnyStorage :=
  (m.entries.findSome? fun e => if e.1 = p then some e.2 else none).getD p

def Origins.set (m : Origins) (dst src : AnyStorage) : Origins

theorem Origins.lookup_set (m : Origins) (dst src p : AnyStorage) :
    (m.set dst src).lookup p =
      if p = dst then src else m.lookup p
```

For each phase, start the outgoing map at `before`. For each assignment
`a`, update `after` with `after.set a.dst (before.lookup a.src)`.
Every source uses the same snapshot. Store the incoming origin directly,
so a lookup follows just one entry even when the origin is also a key.

`set` removes the old entry for `dst` and prepends `(dst, src)` only
when the two differ. It proves uniqueness and absence of identities
when constructing the result. Consumers can use these proofs directly.
Lift `lookup_set` over assignments and phases to recover `execute id`.

`SparseState` pairs `Origins` with the same `Typing` of incoming requirements
as `SymbolicState`. Pass `origins.lookup` to `collectRequirements`. Projecting
a sparse summary to functional origins gives exactly `summarize` for every
trace, including every prefix and failures due to conflicting demands.

```text
Phase                      Origins                 Input demands
Initially                  {}                      {}
{ x1 ← x2, x2 ← x1 }       { x1 ↦ x2, x2 ↦ x1 }    { x1, x2 }
{ x1 ← x2, x2 ← x1 }       {}                      { x1, x2 }
```

Restoring a cell removes its entry. Input requirements accumulate
separately and survive cancellation. The verifier does not depend on
entry order. [Production composition](#composition) still preserves
first destination order for deterministic resolution.

### Correctness of inference

`σ ∘ origins` gives each cell the incoming type of its current origin.
Prove the local result by induction over assignments. Each read adds one
constraint. A conflict leaves no satisfying typing.

```lean
def Satisfies (σ : Typing) (result : Option Typing) : Prop :=
  ∃ req, result = some req ∧ Extends σ req

theorem collectRequirements_correct (r σ : Typing)
    (origins : AnyStorage → AnyStorage) (p : TracePhase) :
    Satisfies σ (collectRequirements r origins p) ↔
      Extends σ r ∧ PhaseReads (σ ∘ origins) p
```

Induct on the processed prefix, maintaining both results together.

```lean
theorem summarize_origins {t : Trace} {s : SymbolicState}
    (h : summarize t = some s) :
    s.origins = execute id t

theorem inferTypes_correct (t : Trace) (σ : Typing) :
    Satisfies σ (inferTypes t) ↔ TraceReads σ t
```

Start with identity origins and no demands. Each successful step updates
origins by forward execution. Since [`execute_eq_origin`](#execution-and-provenance)
gives `σ ∘ execute id prefix = execute σ prefix`, the local theorem adds
exactly the next phase’s reads. A conflicting demand invalidates the
prefix and every extension.

The result is the least typing under `Extends`. It admits execution
and every admissible typing extends it. Thus successful inference
decides `TypeConsistentTrace`. The allocator checks storage compatibility
separately.

```lean
theorem scratchIndependent_iff {t : Trace} :
    ScratchIndependent t ↔
      ∃ r, inferTypes t = some r ∧ ScratchUntyped r
```

For [scratch independence](#appending-a-scratch-independent-continuation),
any witness with untyped scratch forces the minimum to leave scratch
untyped. Conversely, that minimum is itself a witness.

### Refinement and minimum requirements

The same characterization supports [verification](#symbolic-execution-of-both-traces)
and [normalization](#minimum-requirements-after-normalization).

```lean
theorem refines_iff_requirements {a b : Trace} :
    Refines a b ↔
      effect a = effect b ∧
      ∃ ra rb, inferTypes a = some ra ∧
        inferTypes b = some rb ∧ Extends ra rb
```

For the forward direction, apply read preservation to the least input
typing `ra`. By [inference correctness](#correctness-of-inference), output
inference succeeds and `ra` extends its result `rb`. Conversely, `ra`
witnesses input consistency. Every typing admitting the input extends
`ra`, hence `rb`, so it admits the output too.

Composition can remove a read and thereby weaken the requirements.

```text
Input     { x1 ← x2 }, { x1 ← x3 }    requires { x2, x3 }
Composed  { x1 ← x3 }                 requires { x3 }
```

### Symbolic execution of both traces

Summarize the input once. Reject failure. Start the output with identity
origins and a fixed incoming typing `σ`. Check every read against its
origin before updating the phase’s destinations simultaneously.

```lean
σ (origins a.src) = some a.ty
```

This includes discarded reads and reads through scratch. By induction on
phases, the checks succeed exactly when `TraceReads σ output` holds. The
current typing is `σ ∘ origins`, so no output demand map is needed.

| Verification | Incoming typing `σ` | Destinations to compare |
|---|---|---|
| [Ordinary refinement](#refinement-and-minimum-requirements) | Minimum input requirements | Union of program keys in the two sparse origin maps |
| [Joint lowering](#checking-joint-lowering-for-optimality) | Requirements restricted to needed origins | Changed input destinations, with a program write count |

For ordinary refinement, monotonicity extends success on the minimum
typing to every legal input typing. Joint lowering also rejects reads
of incoming values whose only uses disappear during composition.

```text
Input    { x1 ← x2, x2 ← x1 }
Output   saved ← x1, x1 ← x2, x2 ← saved

Storage   Input origin   Output origin
x1        x2             x2
x2        x1             x1
saved     saved          x1

Allowed incoming origins   { x1, x2 }
```

The swap passes. Omitting the save introduces a demand on incoming
`saved` and changes the origin of `x2`. A narrow save followed by a
wide restore cannot pass the read checks because the same incoming
origin would have to admit incompatible widths.

### Checking joint lowering for optimality

The input summary determines a sparse map from changed program cells to
incoming origins. A missing entry means identity. The map’s values select
the incoming requirements that survive normalization.

```lean
def changes (s : SymbolicState) (p : ProgramStorage) : Option AnyStorage :=
  let src := s.origins (.program p)
  if src = (.program p) then none else some src

def NeededOrigin (s : SymbolicState) (loc : AnyStorage) : Prop :=
  ∃ p, changes s p = some loc

noncomputable def optimalRequirements (s : SymbolicState) : Typing := by
  classical
  exact fun loc => if NeededOrigin s loc then s.requirements loc else none
```

The [sparse input origins](#sparse-origins-for-execution) already
enumerate `changes`. A schedule writes only program cells, so every key
has the form `.program p`. By lookup agreement and the absence
of identity entries, `(.program p, src)` occurs exactly when
`changes input p = some src`. Keys are unique even across typed aliases.
Sources may repeat.

[Helper prediction](#arm-routing-theorem) tests this map for nonemptiness.
The joint verifier starts a separate empty output map and a zero counter.
The [Lean checker](../proofs/jit/CloverJIT/JointVerification.lean) reuses
`checkReads` with the restricted incoming typing. It counts program writes
in a separate pass over the candidate trace. C++ can count during execution.

| When | Check |
|---|---|
| Each read | Look up the source in the output map. Require that origin among the input map’s values and check its type against `input.requirements`. This implements [`optimalRequirements`](#why-the-independent-optimality-check-works). |
| Each write | Update the output map, including scratch. Count every program write, even repeated and identity writes. |
| At the end | Check the output origin at every input key and require the write count to equal the input map size. Ignore final scratch destinations. |

Each matching entry forces a write because `src ≠ dst`. The distinct
destinations exhaust the counter, so each is written once and no other
program cell is written. Conversely, correct origins and minimal writes
satisfy both final checks.

```text
Schedule     { x1 ← stack[0] }, { x1 ← x2 }, { x3 ← x1 }
Changed      x1 ↦ x2, x3 ↦ x2
Required     stack[0] : GPR64, x2 : GPR64
Optimal      x2 : GPR64
Writes       2
```

Fan-out requires one incoming value and two program writes. Each variant
below preserves the final program origins and passes ordinary refinement.

| Variant of the two moves from `x2` | Why joint verification rejects it |
|---|---|
| Keep the first load into `x1` | Discarded read and extra program write |
| Load `stack[0]` into unused scratch first | Discarded read only |
| Repeat the move to `x1` | Extra program write only |

In a fan-out from a required stack slot, two loads into distinct final
registers can pass every check. [Resolver tests](#differential-cases)
cover load reuse separately.

### Which locations does a trace touch?

Execute a trace from its **minimum incoming typing**. The final typing
identifies exactly the storage it reads or writes, including live scratch
in a resolver suffix.

```lean
theorem mentions_iff_typed {t : Trace} {r : Typing}
    (h : inferTypes t = some r) (loc : AnyStorage) :
    MentionsStorage t loc ↔ (execute r t loc).isSome = true
```

By [inference correctness](#correctness-of-inference), every read is
legal from `r`. Each read sees a type and each write installs one.
Later writes can change that type but cannot clear it. Conversely, an
untouched location never supplies a read, so no demand accumulates on
its origin. It retains `none` throughout execution. This direction needs
minimality.

Rewriting with [`execute_eq_origin`](#execution-and-provenance) gives
the form used for [normalization](#minimum-requirements-after-normalization).

```lean
theorem mentions_iff_origin_typed {t : Trace} {r : Typing}
    (h : inferTypes t = some r) (loc : AnyStorage) :
    MentionsStorage t loc ↔ (r (origin t loc)).isSome = true
```

### No new program locations

Restrict the [shared lemma](#which-locations-does-a-trace-touch) to
program destinations, where refinement guarantees equal origins.

```lean
theorem Refines.locations {input output : Trace}
    (h : Refines input output) (p : ProgramStorage) :
    Mentions output p → Mentions input p
```

Run both traces from the input’s minimum typing. By [`Refines.types`](#type-preservation)
the output reads are legal and final program typings agree. If the
output mentions `p`, it leaves `p` typed, so the input does too. Apply
`mentions_iff_typed` in reverse to the input. This [proof](../proofs/jit/CloverJIT/InferenceProofs.lean)
needs no minimum typing for the output. Scratch destinations may differ.

Compatibility follows from containment for any allocator predicate.

```lean
theorem compatible_of_subset {interferes : Interference}
    {input output : ProgramStorage → Prop}
    (h : CompatibleStorage interferes input)
    (sub : ∀ loc, output loc → input loc) :
    CompatibleStorage interferes output :=
  fun a b ha hb => h a b (sub a ha) (sub b hb)
```

Apply `compatible_of_subset` to the input and output mentions using
`Refines.locations`. The [scratch contract](#scratch-contract) separately
covers the resolver’s scratch pairs.

Effect equality alone would accept `LoadStack saved ← stack[9999]` for
an empty sequence. Only scratch changes, yet the load could read outside
the frame. Its extra incoming demand violates refinement.

## Lowering transfers

### Composition

Collect distinct destination **storage identities globally**, keeping
first appearance for stable order. For each identity, take its typed
destination from its **last writer**. Follow that destination through
the existing backwards fold, matching only locations of that allocation type.

```lean
def typedLookup {ty : AllocationType} (p : ParallelTransfer)
    (dst : ProgramLocation ty) : ProgramLocation ty :=
  (p.assignments.findSome? fun t =>
    if h : t.ty = ty then
      if t.dst.storage = dst.storage then some (h ▸ t.src) else none
    else none).getD dst

def typedOrigin {ty : AllocationType} (s : Sequence)
    (dst : ProgramLocation ty) : ProgramLocation ty :=
  s.foldr typedLookup dst

abbrev NormalizedTransfer :=
  { p : ParallelTransfer // ∀ t ∈ p.assignments, t.dst.storage ≠ t.src.storage }

def compose (s : Sequence) : NormalizedTransfer
def resolve (p : NormalizedTransfer) : Copies
def lowerSequence (s : Sequence) : Copies := resolve (compose s)
```

The scan returns the original typed source on a match and skips all
other allocation types. Omit final storage identities. Collecting destinations
separately by type would retain obsolete writes.

```text
Phase 1     { d0 ← stack[0], stack[0] ← x1 }
Phase 2     { x2 ← stack[0], stack[0] ← d3 }
Phase 3     { d4 ← stack[0] }
Composed    { d0 ← stack[0], stack[0] ← d3, x2 ← x1, d4 ← d3 }
```

The cell changes from SIMD to GPR and back. The read by `x2` traces
to `x1`. The intermediate GPR occupation disappears. The final write
retains the cell's first position in the output and its last writer's
SIMD64 type. The same rule eliminates redundant writes in a single type.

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

Initialize one pending list in composed order, wrapping every source
in `.program`. A cycle save can redirect a read to `.saved`. Only the
saved value can survive into another step. A temporary lives entirely
within the load and store of a single stack copy.

```lean
inductive PendingSource (ty : AllocationType) where
  | program (loc : ProgramLocation ty)
  | saved

def PendingSource.storage {ty : AllocationType} : PendingSource ty → AnyStorage
  | .program loc => (.program loc.storage)
  | .saved       => .scratch (scratch.saved ty)

structure PendingAssignment where
  ty    : AllocationType
  dst   : ProgramLocation ty
  src   : PendingSource ty
  ready : Bool

inductive Substitution (ty : AllocationType) where
  | save (src : ProgramLocation ty)
  | reuseLoad (slot : StackAccess ty) (dst : ProgramRegisterAccess ty)

def Substitution.apply (sub : Substitution ty) (src : PendingSource ty) :
    PendingSource ty :=
  match src, sub with
  | .saved, _ => .saved
  | .program loc, .save old =>
      if loc.storage = old.storage then .saved else src
  | .program loc, .reuseLoad slot dst =>
      if loc.storage = slot.storage then .program (.reg dst) else src

def PendingAssignment.redirect {ty : AllocationType}
    (a : PendingAssignment) (sub : Substitution ty) : PendingAssignment :=
  if h : ty = a.ty then
    { a with src := Substitution.apply (h ▸ sub) a.src }
  else a
```

A destination is **ready** if no pending source reads its storage.
Initialize the flags by scanning all sources. A `.saved` source counts
as a register read and never blocks a program write.

Choose the first assignment in the highest available priority below.
Use current sources after redirection. Each step emits the indicated
copies and selects at most one substitution.

| Priority | Assignment | Copies | Redirect remaining reads |
|---|---|---|---|
| 1 | Ready register from register | Move | None |
| 1 | Ready register from stack | Load | `.reuseLoad slot dst` |
| 2 | Ready stack from register | Store | None |
| 3 | Ready stack from stack | Load and store through temporary | None |
| 4 | No ready destination | Save old destination, then emit the assignment | `.save readerSource` |

Remove the selected writer, redirect surviving reads of the same type
and [update readiness](#cached-readiness). [Reader agreement](#reader-agreement)
ensures every matching read is redirected. Repeat until empty.

[Lean](../proofs/jit/CloverJIT/Pending.lean) selects a bounded index
(`Fin ps.length`). [C++](../src/jit/materializer_resolver.cpp) uses
`std::ranges::min_element`. First-minimum selection and stable removal
preserve the same tie order, including cycle starts.

### Breaking cycles and reusing loads

If no destination is ready, every written storage location occurs as a source.
There are `n` distinct destinations and exactly `n` source occurrences,
so each destination occurs as a source exactly once. Two facts follow.

- Every source is program storage. No saved value is live, so the next
  save may reuse any earlier save’s register.
- Even if `d ← s` is a load, it is the only read of `s`. Removing it
  leaves no other read of that slot to redirect. Only `d → saved` is
  needed.

```text
Pending         { x1 ← x2, x2 ← x3, x3 ← x1 }
Step copies     Mov saved ← x1, Mov x1 ← x2
Remaining       { x2 ← x3, x3 ← saved }
```

For the first blocked destination `d`, find the unique
`.program readerSource` reading its storage. Use that typed access for
the save and substitution. In `{x1 ← x2, w2 ← w1}` the save reads 32 bits
even though the write replaces 64 bits. The extra scan is linear.

```text
Pending    { stack[0] ← x1, x1 ← stack[1], stack[1] ← d0, d0 ← stack[0] }
Save       LoadStack  dsaved   ← stack[0]
Write      StoreStack stack[0] ← x1
Remaining  { x1 ← stack[1], stack[1] ← d0, d0 ← dsaved }
Finish     LoadStack  x1       ← stack[1]
           StoreStack stack[1] ← d0
           Mov        d0       ← dsaved
```

The need for cross-type scratch separation is clearest when swapping
two stack values. Let `A` and `B` be distinct eight-byte cells.

```text
Pending    { A ← B (GPR64), B ← A (SIMD64) }
Save       LoadStack  dsaved     ← A
Write      LoadStack  xtemporary ← B
           StoreStack A          ← xtemporary
Finish     StoreStack B          ← dsaved
```

If the temporary aliases the save, both cells finish with the old value
of `B`. The temporary dies at the first store, so a subsequent stack copy
can reuse it. The saved value remains live until the final store.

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
  ∀ b ∈ pending, b.src.storage ≠ (.program a.dst.storage)
```

After `d ← s`, **only the assignment writing `s` can become newly ready**.
Removing the assignment consumes one read of `s`. A load redirect consumes
the rest. A cycle save redirects reads of `d`, which leaves the list in
this step. Neither redirect introduces a reader of a remaining destination.
The new source is either `saved` or a register whose write is complete.

For `[x1 ← x2, x2 ← x3, x4 ← x2]`, removing `x1 ← x2` leaves `x2`
blocked because `x4` still reads it. Removing `x4 ← x2` releases `x2`.

Both implementations redirect surviving reads before checking readiness
and skip the check for a consumed scratch source. For a program source,
Lean's [`updateReady`](../proofs/jit/CloverJIT/Substitution.lean) tests for
remaining readers and maps over the survivors if there are none.
C++ calls `find_reader` and, if no reader remains,
finds the unique pending writer, if any, and sets its flag.

### Termination and cost

Every recursive call removes exactly one assignment, even when the step
starts with a save. Pending list length is the termination measure.

For `m` assignments across `p` phases, linear searches
collect `d` distinct destinations in O(p + m·d) time. Each `typedOrigin`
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

The [sequence proof](../proofs/jit/CloverJIT/SequenceProofs.lean) assumes
`TypeConsistent` and the target’s [scratch contract](#scratch-contract).

| Result | How to prove it |
|---|---|
| [`lowerSequence_refines`](#full-resolution) | Chain `compose_refines` and `resolve_refines`. |
| [`lowerSequence_optimal`](#optimality-of-joint-lowering) | Chain `compose_optimal` and the same `resolve_refines`. |
| [`lowerSequence_writes`](#minimal-program-writes) | Count program destinations across resolver steps. |

The [block proof](#block-theorem) lifts refinement to each position.
[Helper prediction](#arm-routing-theorem) uses verifier acceptance to
recognize arms whose transfers cancel.

### Composition correctness

For each last writer's typed destination `dst`, prove

```lean
AnyStorage.program (typedOrigin phases dst).storage = origin (ofSchedule phases) (.program dst.storage)
```

Take any incoming typing `σ` witnessing [`TypeConsistent`](#typing-the-schedule).
Induct on prefixes, using `execute σ` on the projected trace. For each typed
location whose type agrees with the current state, its typed lookup and
storage lookup must agree. Appending one phase gives the induction step.

```lean
origin (ofSchedule (prefix ++ [p])) dst =
  origin (ofSchedule prefix) (lookup (ofPhase p) dst)
```

For a written destination, the last writer supplies the outgoing type.
`TraceReads` ensures its source has that type before the phase, so
the induction hypothesis applies to the source. Untouched cells retain
their type and origin.

Apply [`execute_eq_origin`](#execution-and-provenance) to `σ`.
The incoming origin of each written destination has the last writer’s
type. Wrapping the retained sources in `.program` therefore establishes
`Readable σ` for the initial pending list.

Adapt the [composition proof](../proofs/jit/CloverJIT/CompositionProofs.lean)
to distinct destination storage. Unwritten and restored locations have
identity lookup. Every changed location has a last writer, so composition
retains it with its scheduled origin.

```lean
effect (ofSchedule [(compose phases).val]) = effect (ofSchedule phases)
```

Applying the argument to every admissible typing proves read preservation.
[`Refines.consistent`](#sequence-refinement) then supplies the normalized
phase’s type consistency for resolution.

```lean
theorem compose_refines (s : Sequence) (h : TypeConsistent s) :
    Refines (ofSchedule s) (ofSchedule [(compose s).val])
```

### Reader agreement

Carry `Readable σ ps` through the resolver proof. Here `σ` is the
proof-only typing immediately before processing `ps`.

```lean
def Readable (σ : Typing) (ps : List PendingAssignment) : Prop :=
  ∀ a ∈ ps, σ a.src.storage = some a.ty

def ReadersAgree (ps : List PendingAssignment) : Prop :=
  ∀ a ∈ ps, ∀ b ∈ ps, a.src.storage = b.src.storage → a.ty = b.ty

theorem Readable.readersAgree {σ : Typing} {ps : List PendingAssignment}
    (h : Readable σ ps) : ReadersAgree ps := by
  intro a ha b hb same
  exact Option.some.inj ((h a ha).symm.trans ((congrArg σ same).trans (h b hb)))
```

Two readers of the same storage query the same entry in `σ`. This lemma
supplies agreement wherever substitution needs it. Only readability
needs initialization and preservation in the typing proof.

### One resolver step

Treat the remaining assignments as one parallel phase following the
step’s sequential copies. Preserve scratch sources and ignore readiness.

```lean
structure StepResult where
  copies    : Copies
  remaining : List PendingAssignment

def ofPending (ps : List PendingAssignment)
    (unique : UniqueDestinations ps) : TracePhase :=
  { assignments := ps.map fun a => ⟨a.ty, (.program a.dst.storage), a.src.storage⟩
    unique := by ... }
```

For a nonempty pending list `ps`, let `r` be the result of one step.
`h` and `h'` witness unique destination storage before and after that
step. `Readable σ ps` is exactly `PhaseReads σ (ofPending ps h)`.
The [step proof](../proofs/jit/CloverJIT/ResolverProofs.lean) compares
two traces, including the pending work on each side.

```lean
Refines [ofPending ps h]
  (ofCopies r.copies ++ [ofPending r.remaining h'])
```

The [pending invariants](../proofs/jit/CloverJIT/Pending.lean)
require unique destinations, no identities, exact readiness and
a witness for `Readable σ ps`. This witness establishes input consistency.
Prove effect equality and read legality for **every** typing
that makes the pending list readable. A `PendingSource` can only be a
program location or a save. The [scratch contract](#scratch-contract)
keeps temporaries disjoint from either source.

| Step | Why the remaining reads still see their values |
|---|---|
| Ordinary ready write | No pending reader needs the overwritten storage. |
| Reused load | The destination now contains the original slot value. Redirect all matching reads to it. |
| Cycle break | Save the old destination using its unique reader’s type before overwriting it. The [counting argument](#breaking-cycles-and-reusing-loads) makes the save free. |

`Readable.readersAgree` ensures typed substitution redirects every
matching storage read. The replacement register lies outside the remaining
destinations. A stack copy’s temporary preserves every saved source by
`savedTemporary`, even for a different type. The [readiness update](#cached-readiness)
changes only flags.

For each `σ` admitting `[ofPending ps h]`, these facts establish

```lean
TraceReads σ (ofCopies r.copies ++ [ofPending r.remaining h'])
```

This checks each emitted read and leaves the remaining phase readable.

### Full resolution

Induct on the pending list length. An empty pending phase refines to
the empty trace. For a nonempty list, write `P` and `Q` for the pending
phases before and after one step, `C` for the step’s copies projected to
a trace, and `R` for the recursively emitted trace.

The step leaves `Q` readable under the typing after `C`. Apply the
induction hypothesis to this smaller pending list, then use
[`Refines.continue`](#refining-a-suffix) to finish the step.

```lean
-- step : Refines [P] (C ++ [Q])
-- ih   : Refines [Q] R
-- goal : Refines [P] (C ++ R)
exact step.continue ih
```

For a swap, the first step makes the scratch dependency explicit.

```text
P   { x1 ← x2, x2 ← x1 }
C   { saved ← x1 }, { x1 ← x2 }
Q   { x2 ← saved }
```

`[Q]` requires `saved`. Prepending `C` discharges that demand, leaving
only `x1` and `x2` at entry. Initially wrapping every source in
`.program` preserves the normalized phase’s trace. Projection of copy
lists commutes with concatenation, so `C ++ R` is the resolver output.

```lean
theorem resolve_refines (p : NormalizedTransfer)
    (h : TypeConsistent [p.val]) :
    Refines (ofSchedule [p.val]) (ofCopies (resolve p))

theorem lowerSequence_refines (s : Sequence) (h : TypeConsistent s) :
    Refines (ofSchedule s) (ofCopies (lowerSequence s)) :=
  let comp := compose_refines s h
  comp.trans (resolve_refines (compose s) comp.consistent)
```

### Minimum requirements after normalization

**Composition is optimal under refinement.** For any implementation `t`
that refines a schedule, the normalized phase in turn refines `t`.

```lean
theorem compose_optimal {s : Sequence} {t : Trace}
    (h : Refines (ofSchedule s) t) :
    Refines t (ofSchedule [(compose s).val])
```

The [composition proof](../proofs/jit/CloverJIT/CompositionProofs.lean)
uses a stronger fact. Any normalized phase that refines the same input
as `t` also refines `t`.

```lean
theorem NormalizedTransfer.optimal (n : NormalizedTransfer) {input t : Trace}
    (norm : Refines input (ofSchedule [n.val])) (h : Refines input t) :
    Refines t (ofSchedule [n.val])
```

Every assignment in `n` changes a destination. Since the effects agree,
`t` must obtain that destination's value from the same incoming origin.
`TraceReads.origin_typed` forces that origin to have a type in the
minimum typing of `t`. By `Extends.origin_eq`, every legal typing of `t`
agrees there with the minimum. One such typing comes from the common
input and admits `n`, so the type is exactly what the assignment reads.
This covers every read of `n`. Optimality concerns incoming demands.
Instruction count and copy order can still vary.

Apply this lemma to [`compose_refines`](#composition-correctness) to get
`compose_optimal`.

**Exact requirements after normalization.** A normalized phase refines
itself whenever it is type-consistent. Taking the phase itself as the
common input gives the reverse refinement directly. Mutual refinement
then gives equal minimum typings by antisymmetry of `Extends`.

```lean
theorem NormalizedTransfer.requirements_eq (p : NormalizedTransfer)
    {out : Trace} (h : Refines (ofSchedule [p.val]) out) :
    inferTypes out = inferTypes (ofSchedule [p.val])
```

### Optimality of joint lowering

[`lowerSequence_refines`](#full-resolution) establishes correctness.
Joint lowering also refines every other refinement of the schedule.
Chain [composition optimality](#minimum-requirements-after-normalization)
with resolution correctness.

```lean
theorem lowerSequence_optimal {s : Sequence} {t : Trace}
    (h : Refines (ofSchedule s) t) :
    Refines t (ofCopies (lowerSequence s)) :=
  let opt := compose_optimal h
  opt.trans (resolve_refines (compose s) opt.consistent)
```

If a further optimization refines the emitted trace, transitivity makes
it a refinement of the original schedule. `lowerSequence_optimal` then
gives the reverse refinement between the two outputs. They require the
same incoming values, even if one loads a value fewer times.

### Why the independent optimality check works

The normalized phase writes exactly the changed program destinations.
Its sources are the origins selected by [`NeededOrigin`](#checking-joint-lowering-for-optimality).
Each has the type required by the input, by `compose_refines`.

```lean
theorem compose_requirements {s : Sequence} {input : SymbolicState}
    (h : summarize (ofSchedule s) = some input) :
    inferTypes (ofSchedule [(compose s).val]) = some (optimalRequirements input)
```

The [verifier proof](#correctness-of-the-joint-verifier) uses this equality
to compare arbitrary candidates with the normalized phase.

### Minimal program writes

Count writes to a program storage identity across the emitted copies.
This includes writes through any typed alias of that identity. Scratch
destinations are disjoint by the [scratch contract](#scratch-contract).

```lean
def countWrites (cs : Copies) (p : ProgramStorage) : Nat :=
  ((ofCopies cs).flatMap (fun phase =>
    phase.assignments.map (·.dst))).count (.program p)

theorem lowerSequence_writes {s : Sequence} (h : TypeConsistent s)
    (p : ProgramStorage) :
    countWrites (lowerSequence s) p =
      if effect (ofSchedule s) p = (.program p) then 0 else 1
```

Each changed origin forces a write. Normalization gives exactly one
assignment to each such destination. The [resolver proof](../proofs/jit/CloverJIT/ResolverProofs.lean)
establishes a stronger structural property. After filtering out scratch
writes, the emitted destinations are a permutation of the pending
destinations, including any duplicates. This holds for every pending
list, even without a validity or scratch safety assumption.

```lean
theorem resolvePending_writes (ps : List PendingAssignment) :
    (programWrites (resolvePending ps)).Perm (ps.map (·.dst.storage))
```

The proof follows the resolver recursion.

- The empty list emits nothing.
- A [step](#one-resolver-step) removes one assignment and writes its
  destination once. A cycle save writes only `.saved`. A stack copy
  loads into `.temporary` before its single store.
- Redirection and readiness updates leave remaining destinations intact.

Permutation preserves the count at each storage identity. Applied to
the normalized phase, this gives exactly one store per changed stack cell. Refinement and
optimality alone allow `load x1, stack[0]` followed by a redundant store
back to `stack[0]`. A later rewrite must preserve the write count separately.

### Correctness of the joint verifier

The verifier runs on the schedule and candidate copies. Its proof uses
the normalized phase as a reference. Execution never calls composition
or resolution.

```lean
def Correct (s : Sequence) (cs : Copies) : Prop :=
  Refines (ofSchedule s) (ofCopies cs)

def Optimal (s : Sequence) (cs : Copies) : Prop :=
  ∀ t : Trace, Refines (ofSchedule s) t → Refines t (ofCopies cs)

def MinimalWrites (s : Sequence) (cs : Copies) : Prop :=
  ∀ p : ProgramStorage, countWrites cs p =
    if effect (ofSchedule s) p = (.program p) then 0 else 1

theorem correct_optimal_iff (s : Sequence) (cs : Copies) (h : TypeConsistent s) :
    (Correct s cs ∧ Optimal s cs) ↔
      Refines (ofSchedule [(compose s).val]) (ofCopies cs) :=
  ⟨fun hc => hc.2 _ (compose_refines s h),
   fun hr => ⟨(compose_refines s h).trans hr,
              fun _ ht => (compose_optimal ht).trans hr⟩⟩

theorem verifyJoint_correct (s : Sequence) (cs : Copies) :
    verifyJoint s cs = true ↔
      Correct s cs ∧ Optimal s cs ∧ MinimalWrites s cs
```

If input inference fails, the checker rejects and `Correct` is false.
Otherwise [sparse lookup agreement](#sparse-origins-for-execution) and
the map invariants relate the finite checks to `changes`. Then `correct_optimal_iff` reduces the proof to refinement of the
normalized phase and `MinimalWrites`.

- **Reads.** By [`compose_requirements`](#why-the-independent-optimality-check-works),
  the normalized phase’s minimum typing is `optimalRequirements input`.
  The [read checks](#symbolic-execution-of-both-traces) succeed exactly
  when the candidate admits this typing. By monotonicity this is equivalent
  to admitting every typing that admits the normalized phase.
- **Writes.** By `compose_refines` the normalized phase has the input’s
  effect. The [entry and counter checks](#checking-joint-lowering-for-optimality)
  together are equivalent to matching that effect and satisfying
  `MinimalWrites`.

The materializer’s three guarantees now imply acceptance directly.

```lean
theorem verifyJoint_lowerSequence (s : Sequence) (h : TypeConsistent s) :
    verifyJoint s (lowerSequence s) = true :=
  (verifyJoint_correct s (lowerSequence s)).mpr
    ⟨lowerSequence_refines s h, fun _ ht => lowerSequence_optimal ht,
      lowerSequence_writes h⟩
```

This theorem covers Lean’s checker on typed copies under the scratch
contract. The allocator checks storage compatibility. [Differential tests](#differential-tests-for-the-materializer) cover correspondence
with C++ and deterministic choices omitted from the contract.

### Independently lowering subsequences

Joint lowering is the production strategy. The proof also permits
splitting a position **between parallel phases** and concatenating the
results in order. Check type consistency and storage compatibility over
the whole position in either case.

```lean
theorem lowerParts_refines (parts : List Sequence)
    (h : TypeConsistent parts.flatten) :
    Refines (ofSchedule parts.flatten)
      (ofCopies (parts.flatMap lowerSequence))
```

Induct on `parts`. The empty partition gives two empty traces. For the
first part `A` and remaining schedule `B`, a witness for `A ++ B` admits
`A` and then `B`. Let `C` and `D` be their respective lowered traces.

```text
A ++ B   refines   C ++ B    Refines.append, since B is a valid schedule
B        refines   D         induction hypothesis
A ++ B   refines   C ++ D    Refines.continue
```

Apply [`lowerSequence_optimal`](#optimality-of-joint-lowering) to compare
the strategies directly. Joint lowering refines every partition.

```lean
theorem joint_refines_parts (parts : List Sequence)
    (h : TypeConsistent parts.flatten) :
    Refines (ofCopies (parts.flatMap lowerSequence))
      (ofCopies (lowerSequence parts.flatten)) :=
  lowerSequence_optimal (lowerParts_refines parts h)
```

The converse can fail. Two examples show what a partition can cost.

| Phases lowered separately | Independent lowering | Joint lowering |
|---|---|---|
| `{ x1 ← x2 }` then `{ x1 ← x3 }` | Requires `x2` and `x3` | Requires only `x3` |
| Exit swaps `x1` and `x2`, then an arm swaps them back | Two swaps and a helper | No copies or helper |

[Exact differential tests](#differential-tests-for-the-materializer)
require Lean and C++ to choose the same strategy.

### When joint lowering emits no copies

[SequenceProofs](../proofs/jit/CloverJIT/SequenceProofs.lean) derives
emptiness from correctness and optimality alone.

```lean
theorem correct_optimal_empty_iff {s : Sequence} {cs : Copies}
    (correct : Correct s cs) (optimal : Optimal s cs) :
    cs = [] ↔ ∀ p, effect (ofSchedule s) p = .program p
```

If the copies are empty, correctness gives the identity effect.
Conversely, an identity effect makes the empty trace a refinement of
the schedule. By optimality, the copies must refine that empty trace.
They must therefore run with every cell initially untyped. Even a first
copy writing only scratch would need a typed source.

Two corollaries use this result independently.

- `lowerSequence_empty_iff` follows from `lowerSequence_refines` and
  `lowerSequence_optimal`.
- `verifyJoint_empty_iff` applies to any accepted candidate via
  [`verifyJoint_correct`](#correctness-of-the-joint-verifier), regardless
  of copy order or resolver strategy.

Acceptance must cover the whole position. [Independent lowering](#independently-lowering-subsequences)
can retain copies for phases that cancel across a partition boundary,
even when each part passes its own check.

## Block interface

A block identifies each uninterrupted transfer sequence and keeps its
position visible through lowering and comparison.

### Allocated block

Attach each of the four [transfer points](../src/jit/allocation_problem.h)
to the construct that owns it. Each point supplies an ordered sequence
of zero or more heterogeneous parallel transfers. The Lean input omits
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
| Projected | `TransferBlock Trace` | Common semantics of scheduled phases or emitted copies |
| Described | `TransferBlock TransferEffect` | Origin of each program destination |

A [position](../proofs/jit/CloverJIT/Block.lean)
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
In the table, `++` appends whole phase lists in execution order.

```lean
abbrev ScheduledBlock := TransferBlock Sequence

def schedule (b : AllocatedBlock) : ScheduledBlock
```

| Position | Scheduled sequence |
|---|---|
| First body instruction | `entry ++ before` |
| Later body instruction | `before` |
| Terminator with an empty body | `entry ++ beforeTerminator` |
| Terminator with a nonempty body | `beforeTerminator` |
| Unconditional edge or selected conditional arm | `exit ++ edge.moves` |

**Validity belongs to the scheduled block.** The allocator keeps entry,
before, exit and edge sequences separate. Require consistency at each
present materializer position after scheduling.

```lean
def ValidSchedule (interferes : Interference) (b : AllocatedBlock) : Prop :=
  ∀ pos phases, (schedule b).atPosition pos = some phases →
    ValidSequence interferes phases
```

These positions are gaps before opaque instructions and on individual
arms. They are unrelated to the allocator's early and late operand timings
inside an instruction. Check entry together with the first instruction,
and exit with each arm independently. A GPR exit store followed by a
SIMD edge read of the same cell fails even though each list alone passes.
No agreement is required across original instructions or between arms.

The [publication verifier](#allocator-verification) checks type consistency
on the actual scheduled transfers. Proving that these transfers implement
the allocator’s live ranges remains separate work.

Half-open live ranges `[a, P)` and `[P, b)` can
share a whole cell. The read uses the incoming slice and the write uses
the outgoing slice. Lifetime nonoverlap alone would also allow partial
reuse of a larger cell. Check storage compatibility across the complete
sequence at each position, including across attachment boundaries.

Keeping exit transfers distinct permits [independent lowering](#independently-lowering-subsequences)
of the exit and each arm. Sharing the exit before the branch would also
require proving that moving it across the branch preserves the decision
and the values needed on each arm.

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

## Proof of block materialization

```lean
def materialize (b : AllocatedBlock) : MaterializedBlock :=
  Block.map lowerSequence (schedule b)
```

Prove placement independently, then lift [sequence refinement](#sequence-refinement)
through `Block.map`. Lowering needs no instruction or target ID.

### Coverage of attached transfers

Both descriptions use `schedule`, so a misplaced phase could pass effect
comparison. The [coverage proof](../proofs/jit/CloverJIT/BlockProofs.lean)
compares `(schedule b).atPosition pos` with `b.phasesAt pos`, which reads
the [placement table](#uninterrupted-transfer-sequences) directly from
the attachments. Compare ordered lists including multiplicity, even for
arms with identical targets. Exit `[p, q]` and true moves `[r, s]` give
`[p, q, r, s]` on true and `[p, q]` on an empty false arm.

### Block theorem

Project each block with `Block.map`. The schedule uses `ofSchedule` and
the materialized block uses `ofCopies`. Both projections preserve the
positions and yield a `TransferBlock Trace`.

Compare the ordered instruction IDs, terminator kind and ID, and arm
targets by erasing the traces. Require matching presence at every
position and [refinement](#sequence-refinement) of each present trace.

```lean
def Block.Refines (a b : TransferBlock Trace) : Prop :=
  Block.map (fun _ => ()) a = Block.map (fun _ => ()) b ∧
  ∀ pos, Option.Rel CloverJIT.Refines (a.atPosition pos) (b.atPosition pos)

theorem Block.Refines.trans {a b c : TransferBlock Trace} :
    Block.Refines a b → Block.Refines b c → Block.Refines a c
```

Lean's `Option.Rel.none` covers two absent positions. `Option.Rel.some`
requires a refinement proof for the two present traces, including empty
traces. A missing arm cannot match a present arm with no transfers.
Chain structural equalities and apply `Refines.trans` at corresponding
positions. A later optimization of the copies can use `ofCopies` on
each side and chain its proof directly with materialization.

```lean
theorem materialize_sound {interferes : Interference} (b : AllocatedBlock)
    (h : ValidSchedule interferes b) :
    Block.Refines (Block.map ofSchedule (schedule b))
                  (Block.map ofCopies (materialize b))
```

Mapping `lowerSequence` preserves the erased block. Position lookup
commutes with mapping.

```lean
(Block.map f b).atPosition pos = (b.atPosition pos).map f
```

Absent positions stay absent. At each present position `h` supplies the
type consistency needed by `lowerSequence_refines`.

### Equality of block descriptions

Derive three corollaries for any `h : Block.Refines a b`.

```lean
h.effects   : Block.map effect a = Block.map effect b
h.types     : PreservesTypingAtPositions a b
h.locations : UsesOnlyInputLocations a b
```

`Block.Refines.effects` combines equal structure with equal effects at
each position. For `materialize_sound`, composing the maps recovers
`Block.map scheduledEffect (schedule b) = Block.map copyEffect (materialize b)`.

`Block.Refines.types` applies [`Refines.types`](#type-preservation) to
every typing admitted by the input trace at that position. A projected
schedule needs no incoming scratch. `Block.Refines.locations` applies
[containment](#no-new-program-locations) to program storage locally, so
`compatible_of_subset` needs only that position’s mentions.

Each position starts with identity provenance, even across an original move.

```text
Instruction   Copies before it                     Nonidentity origins
i7            Mov x2 ← x1, Mov x3 ← x2             x2 ↦ x1, x3 ↦ x1
i8            StoreStack stack[0] ← x3             stack[0] ↦ x3
```

After `i7`, the origin of `x3` is `x3` again. The proof makes no assumption
about what `i7` did to it.

### Instruction preservation

Instruction preservation follows by projecting the equal descriptions
onto body IDs. It also holds unconditionally by the structure of
`schedule` and `Block.map`. The same argument covers the terminator kind,
terminator ID and each arm's target.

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
  if edge.moves.isEmpty then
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
branch instruction for it. Equal targets and self-edges require no special
handling.

### Arm routing theorem

The [assembly proof](../proofs/jit/CloverJIT/AssemblyProofs.lean) preserves
the body, copies before the terminator, terminator kind and original
instruction ID. It establishes these cases for every arm.

| Arm in the materialized block | Next block | Helper lookup |
|---|---|---|
| Absent | No such arm | `none` |
| Copy list empty | `.original edge.target` | `none` |
| Copy list nonempty | `.helper source arm` | `some ⟨edge.moves, edge.target⟩` |

The proof checks that `lowerArm` chose the right case and preserved the
copies and target. A `terminal` has no arms. For each present arm the
[block theorem](#block-theorem) gives the scheduled effect of its copies.

**Helper prediction.** Apply [`verifyJoint_empty_iff`](#when-joint-lowering-emits-no-copies)
to the complete arm sequence `exit ++ edge.moves`. For any accepted
candidate, the routing rule above requires a helper exactly when the
sequence changes a program origin. For its successful summary `input`,
the criterion is

```lean
def needsHelper (input : SymbolicState) : Prop :=
  ∃ p src, changes input p = some src
```

Test the [sparse input map](#checking-joint-lowering-for-optimality)
for nonemptiness. Cancelling phases can still demand incoming values,
so testing for reads would be wrong.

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

Assume `ValidSchedule interferes` for every present allocated block.
The [assembly proofs](../proofs/jit/CloverJIT/AssemblyProofs.lean) establish
that the transformed CFG has the same original block IDs as the input.
By the [arm routing theorem](#arm-routing-theorem), every helper has
exactly one referring arm and every helper reference resolves. Apply the
[three block corollaries](#equality-of-block-descriptions) to the routed copies. Each
arm reaches its original target with the scheduled values and types and
uses only scheduled program locations. A helper starts with untyped
scratch and executes the entire arm sequence, including exit transfers. If all input
targets exist, all emitted targets resolve. This argument needs no entry
point, enumeration or induction over paths.

`transformCFG_sound` compares the copies reached through the projected
terminator and helper lookups with the original attachments at each
position. The Lean proof ends here. The [differential tests](#differential-tests-for-the-materializer)
check the C++ builder against these projected results.

## AArch64 instantiation

The AArch64 target defines the allocation types it supports. The generic
Lean model takes that type as its `AllocationType` parameter. The
target uses the following projections for allocation, layout, scratch
binding and emission.

```lean
AArch64.AllocationType.registerClass : AArch64.AllocationType → RegisterClass
AArch64.AllocationType.width         : AArch64.AllocationType → Nat
```

Each [AArch64 case](../proofs/jit/CloverJIT/AArch64.lean) returns a positive
byte count (4, 8 or 16). A spill, reload or
register move copies the actual value width. An instruction’s implicit
extension never authorizes a change of allocation type. The table includes
the wider set of examples in the [differential design](#aarch64-differential-notation).

| Access | Allocation type | Interference |
|---|---|---|
| `w1` or `x1` | GPR32 or GPR64 | Same register `(GPR, 1)` |
| `d2` or `q2` | SIMD64 or SIMD128 | Same register `(SIMD, 2)` |
| GPR64 or SIMD64 at offset 0 | GPR64 or SIMD64 | Same extent `[0, 8)` |
| SIMD128 at offset 0 | SIMD128 | `[0, 16)` overlaps `[0, 8)` |

For example, the allocator can define interference as intersection of
storage footprints. A register occupies one unit regardless of access
width. A stack access occupies the units in its half-open address range.
Bytes work universally. A coarser unit works when every offset and width
is a multiple of its size. An interval comparison gives the same answer
without constructing sets.

With this predicate, stack extents in one sequence must be identical or
disjoint. The last two table rows cannot occur together, even in different
phases. Adjacent ranges are legal. Partial overlap could let one read block
several destinations, invalidating the [cycle argument](#breaking-cycles-and-reusing-loads).

## C++ allocation contract

### Target configuration

The [AArch64 target](../src/jit/aarch64_allocation_constraints.cpp)
reserves `x16` and `x17` for GPRs and `v30` and `v31` for SIMD.
[AllocationConstraints](../src/jit/allocation_constraints.h) stores a
pair per class. Its [register definitions](../src/jit/physical_register.cpp)
check the class, distinctness and exclusion from the allocation order.

Resolve each symbolic role by looking up `ty.registerClass` and applying the
requested width in the target adapter. For example, `w16` and `x16`
can serve as saved accesses to the same register. Validate the
[scratch contract](#scratch-contract) across types. Reject any overlap
between roles and any overlap within a role that has distinct storage
identities. No per-type table is required.

### Allocator output

[`allocate_registers`](../src/jit/register_allocator.cpp) prepares the problem,
assigns bundles, creates the frame layout, publishes the allocation and
verifies it against the original CFG. It returns a `PublishedAllocation`
or a `RegisterAllocationError`.

The [backend](../src/jit/aarch64_backend.cpp) passes the original CFG,
schedule and scratch pairs to `materialize_cfg`.
Both graphs live in one compilation session. [`AllocationAndCFG`](../src/jit/aarch64_backend.h)
owns the publication and [branch overlay](#instruction-id-overlay) through
observation and emission.

```cpp
class PublishedAllocation
{
public:
    const ResolvedTransferSchedule &transfers() const;
    const OccurrenceAssignments &assignments() const;
    uint32_t managed_frame_spill_extent() const;
};
```

During [publication](../src/jit/allocation_publication.cpp), schedule and
assignment construction share a temporary index from occurrences to final
bundles and one frame layout. Only the [published result](../src/jit/allocation_publication.h)
survives. Bundle IDs, fragments and abstract spill slots stay private.

The [`TransferSchedule` concept](../src/jit/transfer_schedule.h) pairs the
[existing transfer points](../src/jit/allocation_problem.h) with the
original CFG to obtain an [allocated block](#allocated-block). Production
and the differential runner share one transfer representation. The current
allocator stores a register class on each bundle. Publication maps that
class to [GPR64 or SIMD64](../src/jit/allocation_type.h) for regular
transfers and fixed operand copies, including stack-to-stack transfers.

```cpp
struct Transfer
{
    AllocationType type;
    PhysicalLocation source;
    PhysicalLocation destination;
};

using ParallelTransfer = std::span<const Transfer>;
using TransferSequence = absl::InlinedVector<ParallelTransfer, 2>;
```

`entry(block)`, `before(id)`, `exit(block)` and `edge(edge)` return ordered
sequences by value. Each owns its phase descriptors and borrows immutable
transfers from the provider throughout materialization. This supports
concatenation without copying transfers or borrowing a local descriptor
array. Query exit once per branch and each arm by its original `BlockEdge *`,
even when targets coincide.

[`compose_transfers`](../src/jit/materializer_composition.cpp) takes the complete
sequence and returns one owning vector in [first-destination order](#composition),
retaining the last writer’s type.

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
  the [shared frame layout](#shared-frame-layout). Carry the full
  allocation type even for stack-to-stack transfers.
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

Ordinary [composition](#composition) traces both destinations back to
`x2`, so the fixed copy needs no reload.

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

Populate results and temporaries first, ordinary inputs next and fixed
operands last. Input lookup follows two rules.

1. Return the override for `(original_instruction_id, operand_index)`
   when present. Skip this lookup for an empty table.
2. Otherwise read the defining instruction ID with
   [`instruction.operand_word(operand_index)`](../src/jit/instruction.cpp)
   and return its result location. The caller already has the instruction.

`assign_input` compares against that same definition. A forwarding guard
can define a new result after a split, so the live range’s origin would
give the wrong fallback. An exact match clears an earlier override, even
when a fixed copy follows a split. Keep overrides for differences in
register, frame offset or stack kind. Two kinds can alias for transfers
yet require distinct occurrence assignments.

This supports repeated arguments in different registers. Scheduled
transfers implement edge arguments. Neither their retained references
nor snapshot operands need a program-value lookup.

### Shared frame layout

The allocator resolves transfers and occurrence assignments using one
[`AllocationFrameLayout`](../src/jit/allocation_publication.cpp).
Slot `i` maps to `-(ordinary_extent + i + 1)`, where `ordinary_extent` is
the ABI-aligned size of locals and temporaries in frame slots.

Occurrence lookup and the [backend's](../src/jit/aarch64_backend.cpp)
managed frame spill extent use the same layout. Normalize the signed frame offset
to bytes before forming the extent with the transfer width. Today each
offset unit is eight bytes. Preserve the original stack kind and offset
units for emission. Frame layout is outside the Lean proof.

| Spill policy | When can two ranges share a cell? |
|---|---|
| [Existing allocator](../src/jit/register_assigner.cpp), unchanged | `previous.end < next.start`. Touching ranges receive distinct slots even within a class. |
| Replacement allocator | `previous.end ≤ next.start` is permitted with a [valid schedule](#uninterrupted-transfer-sequences). A reload can consume the old value as a store replaces it. |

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
  Allocation types agree with the bundles and register operands match the
  declared class. Reserved scratch registers stay out of
  program assignments and transfer endpoints.
- Published results, temporaries and effective inputs agree with the
  verified allocation, including forwarded definitions and fixed copies.
- Check [live-through values](#storage-and-interference) against transfer
  writes using allocation liveness and physical interference. Checking
  only the published transfer endpoints cannot establish this property.
- [`verify_transfer_sequence`](../src/jit/allocation_verifier.cpp) checks
  every original phase at one [scheduled position](#uninterrupted-transfer-sequences)
  before composition. It keeps the current allocation type and last writing
  phase for each storage identity. A first read of unknown storage establishes
  its type. All reads must agree with the current types before writes replace
  them. A second write to the same storage in one phase fails.
- Every accessed identity stays in the table for the whole position, so
  even discarded accesses participate in [interference checks](#storage-and-interference).
  The allocator only needs to decide type consistency. Tracking origins and
  minimum incoming requirements remains the [differential verifier's](#differential-tests-for-the-materializer)
  responsibility. The materializer receives neither a type map nor an
  interference callback.

A parallel phase may read a slot at one type and replace it with a
different type. Subsequent phases must read the new type. The current
allocator still assigns separate spill slots to touching lifetimes.

## C++ projection

### Block-local lowering on the source CFG

Production and differential fixtures both use real CFGs. The
[builder](../src/jit/cfg_materializer.h) accepts any transfer schedule
and calls [`materializer::lower_transfers`](../src/jit/materializer_resolver.cpp)
for each uninterrupted sequence.

```cpp
template<TransferSchedule Schedule>
void MaterializedBlockBuilder::materialize_block(
    const Block &original, const Schedule &schedule);
```

The [builder](../src/jit/cfg_materializer.cpp) allocates original blocks
before resolving targets, including backedges. One traversal applies the
[placement table](#uninterrupted-transfer-sequences), emits copies before
each instruction and reuses non-branches. For branches, visit true before
false, taking each arm’s target and arguments from the same original
edge. Record rebuilt branches in the [overlay](#instruction-id-overlay).
Only arms with remaining copies need helpers.

### Assembling the emission CFG

Even an empty or fully cancelled schedule yields a fresh
[`ControlFlowGraph`](../src/jit/control_flow_graph.h) at `IRLevel::Machine`.
The original `MachineSSA` graph remains intact. Both graphs share
[`CompilationStorage`](../src/jit/compilation_storage.h).

Rebuilt originals retain source order, including the mapping of normal
and exception entries. Helpers follow in source and arm order. At each
position the mixed resolver produces a single ordered copy list. The
builder preserves interleaving, including across scratch saves and restores.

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

The [resolver](../src/jit/materializer_resolver.h) produces one ordered
vector of copies. A pending source holds a program location or a saved
marker. Each emitted copy carries its allocation type once. Its register
operands use the same alternatives as `RegisterAccess`. Projection maps
`.saved` and `.temporary` to the [target bindings](#target-configuration)
at that type. It preserves program register numbers, stack
kinds and offsets. Frame layout has already resolved spill slots.

### Machine instructions and verification

The [instruction definitions](../src/jit/instruction.def) admit the reused
`MachineSSA` instructions at `Machine`. Three `Machine`-only instructions
correspond to the alternatives of [`CopyOperation`](../src/jit/materializer_resolver.h).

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
currently encodes the eight-byte operation for each register class.
The [CFG materializer](../src/jit/cfg_materializer.h) checks every input
transfer before the resolver composes the phases. An unsupported width
violates the Machine contract even if consecutive swaps cancel. The
generic mixed resolver can still operate on other widths in isolation.

Before enabling another width in a class, preserve the copy width through
Machine projection, verification and encoding. Register attributes alone
cannot distinguish `w1` from `x1`. The present layout and addressing
limits describe the shipped subset.

All three instructions have `MachineState` effects and encode `None` for both result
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

`SideExitBindings` maps each owner instruction ID to a binding ID.
A binding pairs the region ID with its ordered `TransitionLocation`
arguments, including duplicates.

[`build_aarch64_side_exit_bindings`](../src/jit/aarch64_transition.cpp)
walks blocks in storage order and instructions in program order. For
each side-exit owner, including a terminal, it resolves the trailing
recovery operands by index and converts them to saved-state locations.
Assign IDs on first occurrence, including owners with zero arguments.
Only the binding vector and owner map survive construction.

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
[C++](../tests/materializer_differential/runner.cpp) runners read the
same [version 2 fixtures](../tests/materializer_differential/fixtures/)
and emit complete symbolic results before layout or fallthrough elimination.

Lean assembles each block once and projects its original and possible
helpers from that result. The C++ runner uses an independent
[forward pass](../tests/materializer_differential/verification.cpp) for
input validation, helper prediction and copy verification. Production composition keeps its
[typed backwards lookup](#composition).

1. Summarize each complete input position once using
   [sparse origins](#sparse-origins-for-execution).
   Reject inconsistent inputs. Each arm uses `exit ++ edge.moves`.
2. [Predict helpers](#arm-routing-theorem) from the arms’ origin maps. Match
   them in assembly order to the remaining C++ blocks and require exact
   coverage. Translate actual targets through that mapping so swapped
   arms remain visible.
3. During [projection](../tests/materializer_differential/projection.cpp),
   stream actual copies through a fresh [joint verifier](#correctness-of-the-joint-verifier)
   before each original instruction and terminator and for each helper body.
   Finish even empty runs to detect missing writes. A helper uses the summary
   of its predicted arm, independently of observed branch targets.
   The [projection checks](../proofs/jit/materializer-differential-format.md#producing-comparable-results)
   also cover branch overlays, concrete stack attributes and parameter
   preservation before serialization.

Python compares the assembled CFGs exactly. This checks routing,
instruction order and access metadata that the semantic checks omit.

### AArch64 differential notation

The [fixture target](../proofs/jit/CloverJIT/MaterializerDifferential/Target.lean)
instantiates the generic Lean model for AArch64.
The [version 2 format](../proofs/jit/materializer-differential-format.md#locations-and-configuration)
gives each allocation type its own prefix.

| Allocation type | Register | Stack | Saved | Temporary |
|---|---|---|---|---|
| GPR32 | `w0` | `wstack0` | `wsaved` | `wtemporary` |
| GPR64 | `x0` | `xstack0` | `xsaved` | `xtemporary` |
| SIMD64 | `d0` | `dstack0` | `dsaved` | `dtemporary` |
| SIMD128 | `q0` | `qstack0` | `qsaved` | `qtemporary` |

Each transfer or copy uses one prefix throughout. A stack suffix indexes
the fixture’s slot table. `xstack0` and `dstack0` cover the same eight
bytes. `wstack0` and `xstack0` partially overlap and cannot appear in one
uninterrupted sequence. Scratch names appear only in output. `wsaved` and
`xsaved` access the same GPR scratch binding at different widths.

A phase has one destination set across all types. The runners validate
each complete scheduled sequence before lowering. The flat output body
records execution order, which can differ from input order when a reader
must run before a writer. Exact comparison checks this order and every
operand prefix. For example, the Lean-only cycle
`{x1 ← x2, w2 ← w1}` produces the following copies.

```json
[
  ["mov", "wsaved", "w1"],
  ["mov", "x1", "x2"],
  ["mov", "w2", "wsaved"]
]
```

The shared fixtures cover GPR64 and SIMD64. The [Lean width fixture](../proofs/jit/fixtures/widths.json)
and [C++ resolver tests](../tests/test_jit_materializer_resolver.cpp)
exercise other widths before Machine projection. The generic proofs
remain independent of AArch64 names and supported types.

### Aliased stack slots in fixtures

The [slot table](../proofs/jit/materializer-differential-format.md#locations-and-configuration) requires unique
`(kind, offset)` pairs. For example,

```json
[
  {"kind": "local_or_temporary", "offset": -7},
  {"kind": "spill_slot", "offset": -7}
]
```

| Purpose | Identity | Consequence |
|---|---|---|
| Dependency and uniqueness checks | Resolved extent | `dstack0` and `xstack1` occupy the same eight bytes. Writing both in a phase is invalid. |
| Typed lookup | Extent and allocation type | `dstack0` and `dstack1` match. `xstack1` has a different type. |
| Exact comparison | Prefix and original slot index | `{xstack1 ← x1, d0 ← dstack0}` must load from `dstack0` before storing to `xstack1`. |

Lean retains the index on the access. The [C++ projection](../tests/materializer_differential/projection.cpp)
recovers it by kind and offset. Comparing the exact index detects
substitution of an alias even when the storage effect is unchanged.

### Differential cases

The [Hypothesis campaigns](../tests/materializer_differential/campaign.py)
vary phase counts at all four points. The [comparator](../tests/materializer_differential/compare.py)
retains failing inputs and diagnostics. Use Lean examples for abstract
targets with aliases AArch64 cannot express.

| Case | What to exercise |
|---|---|
| Placement | Terminator-only blocks, self-edges, shared successors, equal targets with different moves, cancellation on one arm |
| Composition | Duplicate arguments, cancelling swaps and fan-out after a swap |
| Readiness | A register blocked by a store, multiple readers and a load redirect that frees a write to the same slot |
| Scratch | Same-role sharing across widths, disjoint cycles and a stack copy with a different type’s save live |
| Target validation | Reject scratch/program overlap and saved/temporary overlap across types. On an abstract target, reject distinct interfering identities within the saved role and within the temporary role. |
| Classes | Opposing cross-class dependencies, a mixed cycle saving the reader's class, fan-out and slot reuse after an opaque instruction |
| Composition across classes | A slot changing class twice, overwritten writers, typed lookup and cancellation |
| Widths | A register changing occupants, a cycle saving the narrower incoming value, and incompatible reads of one register at different widths |
| Inference | Check exact minimal demands, overwritten reads, simultaneous retyping and conflicts across phases. |
| Refinement | Accept dropped demands after composition. Allow a live save in a suffix and discharge it by prepending its writer. Reject new demands, changed types, scratch demands at schedule entry and matching failures. |
| Sparse origins | Compare lookup with functional execution after each phase. Check unique keys, removal of restored identities, retained demands after two swaps and distinct destinations sharing an origin. |
| Symbolic execution | Accept a swap through scratch. Reject a missing save, a wrong-width read, a discarded read that introduces a new demand, and an extra nonidentity write to a program destination absent from the input. |
| Program writes | Compare the counter with the per-location specification across cycles, stack swaps, fan-out and cancellations. Reject duplicate writes, a store back to an unchanged source and a missing write offset by an extra write elsewhere. |
| Joint optimality | Retain a dead load before an overwriting move. Refinement must pass and optimality must fail. Check that fan-out counts a shared origin once. |
| Lean proof examples | Wrong first-read type with equal origins, overwritten scratch read before a save, and cancelling swaps |
| Independent lowering | Compare joint and split lowering of cancelling exit and arm swaps. Show that serializing a single parallel swap without a save changes its effect. |
| Slot aliases | Generate shared offsets across kinds. Exercise read-before-write order, composition through an alias and rejection of duplicate pairs and aliased destinations. |
| Extents | Equal ranges with different classes, adjacent ranges, containment and partial overlap across phases, including cancelled writes |
| Invalid inputs | Aliased destinations across classes, disagreeing incoming readers, mismatched intermediate reads even if later discarded, and mismatches spanning entry/before or exit/edge |

The [composition tests](../tests/test_jit_materializer_composition.cpp),
[resolver tests](../tests/test_jit_materializer_resolver.cpp) and
[directed fixtures](../tests/materializer_differential/fixtures/) pin
deterministic choices that effect equality alone cannot distinguish.

| Input phases in order | Expected choice |
|---|---|
| `{x0 ← stack[0], stack[0] ← x0}` | Save `x0`, reload it and store from `saved`. Only the save substitution applies. |
| `{x1 ← x2, x2 ← x1}`, `{x1 ← x2}`, `{x1 ← x3, x2 ← x4}` | Emit `x1 ← x3` before `x2 ← x4`. Restoring `x1` temporarily keeps its first position. |
| `{x1 ← stack[0]}`, `{x2 ← x1, stack[1] ← x1}` | One load followed by a move and a store. |
| [Blocked register](#breaking-cycles-and-reusing-loads) | Store, load, store. The last store reads `x0`. |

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
| Stack kind | Substitute a different slot index at the same offset, keeping the access prefix unchanged. |
| Copy placement | Move a copy across an original instruction without changing either instruction. |
| Class coverage | Remove all copies of one class from a helper with mixed transfers. |
| Interleaving | Regroup a mixed sequence by class or bind a cycle save to the writer's class instead of the reader's. |
| Branch identity | Change a branch's symbolic instruction ID to another original branch of the same kind. Keep its targets unchanged. |

The [C++ runner tests](../tests/materializer_differential/test_runner.cpp)
also exercise the projection before serialization. They check scratch and
stack decoding, detect incorrect arguments, parameters, conditions and
overlay entries, and ensure incorrect routing survives serialization so
the comparator can see it.

### Integration tests for production adapters

The differential harness supplies a schedule. These tests cover the real
producer and consumers on either side of that boundary.

`SeparatesTouchingSimdAndGprSpills` and `SeparatesTouchingGprSpills`
pin the current allocator’s spill policy. Explicit materializer schedules
exercise shared slots at touching boundaries. A future allocator that
reuses these slots needs end-to-end tests of the schedules it produces.

| Boundary | Evidence |
|---|---|
| Allocation | [Constraint tests](../tests/test_jit_allocation_constraints.cpp) check scratch pairs. [Allocator tests](../tests/test_jit_register_allocator.cpp) cover touching spill intervals, stack kinds, fixed operands, forwarding across splits and duplicate arguments. |
| Projection | [CFG materializer tests](../tests/test_jit_cfg_materializer.cpp) exercise entry and terminal composition, arm order, cancellation on one arm, backedges, scratch bindings, exception entries and copied metadata. [CFG tests](../tests/test_jit_cfg.cpp) check IR legality. |
| Emission | [AArch64 execution tests](../tests/test_aarch64_execution.cpp) cover the bisect regression, branch fusion, fallthrough and spill reuse. An encoding-only graph checks eight exact move, load and store words with empty assignments. |
| Recovery | The [transition tests](../tests/test_aarch64_transition.cpp) place `3.25` in spill slot `-7` and `99.0` in the saved SIMD register. The emitted transition delivers a boxed `3.25` to the interpreter accumulator. |
| Observation | [Observer tests](../tests/test_aarch64_execution.cpp) cover an empty schedule and repeated call arguments. [Printing tests](../tests/test_jit_ir_print.cpp) distinguish a definition's original register from each use's location. |

### Verification record

**Width-aware Lean model (version 2).** The standalone Lean 4.35.0
[build and runner tests](../proofs/jit/README.md#build) passed, including
the format, runner and CLI suites. The [audit](../proofs/jit/CloverJIT/Audit.lean)
guards 82 claims. Two use no axioms, six use only `propext`, 66 use
`propext` and `Quot.sound`, and eight additionally use `Classical.choice`.
The latter occurs in optimal requirements, write verification and helper
prediction. The audit excludes the JSON adapters.

**Mixed C++ path (version 2).** At `e6bd52e3` the C++ joint verifier
accepted every generated output. Lean and C++ produced identical graphs
in all 1,100 [seeded comparisons](../proofs/jit/materializer-differential-format.md#recorded-campaign-results).
Each seed reproduced all ten coverage counts from `6bbc7159`. The 32
Python tests passed, including comparisons of both runners against all
13 hand-written [shared fixtures](../tests/materializer_differential/fixtures/).

The campaign exercises eight-byte GPR and SIMD transfers through the
production materializer. Explicit schedules cover slot reuse across
classes even though the current allocator separates touching spill
intervals. The comparison ends before layout and native emission.
The [production adapter tests](#integration-tests-for-production-adapters)
cover those boundaries separately. All 55 focused C++ tests, the C++ CLI
check and the full Debug suite passed.

**Historical per-class implementation (version 1).** The earlier Lean
audit guarded 29 claims. The following results cover that implementation.

- The directed comparison, 26 Python harness tests and all 1,100 exact
  comparisons across [seeds 4200–4204](../proofs/jit/materializer-differential-format.md#historical-version-1-results)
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
