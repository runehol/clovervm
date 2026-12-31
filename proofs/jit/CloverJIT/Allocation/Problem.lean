import CloverJIT.Block
import CloverJIT.StackLocation

namespace CloverJIT.Allocation

abbrev Position := Nat

def early (p : Position) := p - p % 2
def late (p : Position) := early p + 1
def next (p : Position) := early p + 2

/-- Half-open physical coverage. -/
structure Interval where
  start : Position
  stop : Position
  deriving DecidableEq, Repr

def Interval.length (i : Interval) := i.stop - i.start
abbrev Interval.contains (i : Interval) (p : Position) := i.start ≤ p ∧ p < i.stop
abbrev Interval.covers (i j : Interval) := i.start ≤ j.start ∧ j.stop ≤ i.stop
abbrev Interval.overlaps (i j : Interval) := max i.start j.start < min i.stop j.stop

/-- A class enumerates registers once. The target supplies the access for
    each width. Fixed operands may also name non-allocatable locations. -/
structure AllocationTarget (T : Target) where
  RegisterClass : Type
  classEq : DecidableEq RegisterClass
  registerClass : T.AllocationType → RegisterClass
  Register : RegisterClass → Type
  registers : (c : RegisterClass) → List (Register c)
  access : (ty : T.AllocationType) → Register (registerClass ty) → T.ProgramRegisterAccess ty
  StackArea : Type
  stackLocation : {ty : T.AllocationType} → T.StackAccess ty → StackLocation StackArea
  validFixed : {ty : T.AllocationType} → ProgramLocation T ty → Bool
  interferes : Interference T
  interferenceDecidable : DecidableRel interferes

attribute [instance] AllocationTarget.classEq AllocationTarget.interferenceDecidable

variable {T : Target} {ty : T.AllocationType}

def AllocationTarget.candidates (a : AllocationTarget T) (t : T.AllocationType) :
    List (ProgramLocation T t) :=
  (a.registers (a.registerClass t)).map fun r => .reg (a.access t r)

/-- Slot indices are local to a size class. Frame layout supplies offsets later. -/
structure SpillSlotId where
  size : Nat
  index : Nat
  deriving DecidableEq, Repr

inductive Location (T : Target) (ty : T.AllocationType) where
  | physical (loc : ProgramLocation T ty)
  | spill (slot : SpillSlotId)

def nextSlotIndex : List SpillSlotId → Nat
  | [] => 0
  | s :: rest => max (s.index + 1) (nextSlotIndex rest)

def freshSlot (T : Target) (t : T.AllocationType)
    (used : List SpillSlotId) : SpillSlotId :=
  ⟨T.width t, nextSlotIndex (used.filter fun id => id.size == T.width t)⟩

structure BlockEdgeId where
  index : Nat
  deriving DecidableEq, Repr

inductive OccurrenceAnchor where
  | operand (id : InstructionId) (index : Nat)
  | result (id : InstructionId)
  | temporary (id : InstructionId) (index : Nat)
  | clobber (id : InstructionId) (index : Nat)
  | edgeArgument (edge : BlockEdgeId) (index : Nat)
  deriving DecidableEq, Repr

inductive OccurrenceKind where
  | use | defn
  deriving DecidableEq, Repr

inductive RegisterPreference where
  | none
  | preferRegister
  deriving DecidableEq, Repr

inductive LocationRequirement (T : Target) (ty : T.AllocationType) where
  | anyLocation (preference : RegisterPreference)
  | anyRegister
  | fixedLocation (loc : ProgramLocation T ty)

structure Occurrence (T : Target) (ty : T.AllocationType) where
  position : Position
  kind : OccurrenceKind
  anchor : OccurrenceAnchor
  requirement : LocationRequirement T ty

def Occurrence.benefitsFromRegister (o : Occurrence T ty) : Bool :=
  match o.requirement with
  | .anyLocation preference => preference == .preferRegister
  | .anyRegister | .fixedLocation (.reg _) => true
  | .fixedLocation (.stack _) => false

def Occurrence.minimumCoverage (o : Occurrence T ty) : Interval :=
  match o.kind with
  | .use => ⟨early o.position, o.position + 1⟩
  | .defn => ⟨o.position, next o.position⟩

structure LiveRange (T : Target) where
  allocationType : T.AllocationType
  occurrences : List (Occurrence T allocationType)

inductive Connection where
  | blockEdge (edge : BlockEdgeId) (argumentIndex : Nat) (parameter : InstructionId)
  | sameAsInput (instruction : InstructionId) (operandIndex : Nat)
  deriving DecidableEq, Repr

def Connection.source : Connection → OccurrenceAnchor
  | .blockEdge e i _ => .edgeArgument e i
  | .sameAsInput id i => .operand id i

def Connection.destination : Connection → OccurrenceAnchor
  | .blockEdge _ _ id | .sameAsInput id _ => .result id

structure LiveRangeScan (T : Target) where
  liveRanges : List (LiveRange T)
  connections : List Connection

def Occurrence.valid (a : AllocationTarget T) (o : Occurrence T ty) : Bool :=
  let validLocation := match o.requirement with
    | .fixedLocation loc => a.validFixed loc
    | _ => true
  validLocation && match o.anchor with
    | .operand .. => o.kind == .use
    | .edgeArgument .. => o.kind == .use && o.position == early o.position
    | .result .. => o.kind == .defn
    | .temporary .. => o.kind == .defn && o.position == early o.position &&
        match o.requirement with
        | .anyRegister | .fixedLocation (.reg _) => true
        | _ => false
    | .clobber .. => o.kind == .defn && o.position == late o.position &&
        match o.requirement with
        | .fixedLocation _ => true
        | _ => false

def Occurrence.canSupplyUses (o : Occurrence T ty) : Bool :=
  match o.anchor with
  | .temporary .. | .clobber .. => false
  | _ => true

abbrev ValidGroup (a : AllocationTarget T) (d : Occurrence T ty)
    (uses : List (Occurrence T ty)) : Prop :=
  d.kind = .defn ∧ d.valid a ∧ (d.canSupplyUses ∨ uses.isEmpty) ∧
  (∀ u ∈ uses, u.kind = .use ∧ u.valid a ∧ next d.position ≤ early u.position) ∧
  uses.Pairwise (fun x y => x.position ≤ y.position)

def WellFormedRange (a : AllocationTarget T) (r : LiveRange T) : Prop :=
  match r.occurrences with
  | [] => False
  | d :: uses => ValidGroup a d uses

instance (a : AllocationTarget T) (r : LiveRange T) : Decidable (WellFormedRange a r) := by
  unfold WellFormedRange
  cases r.occurrences <;> simp only [ValidGroup] <;> infer_instance

/-- Cover the entire interval between the definition and the last read.
    A lone definition occupies its own minimum coverage. -/
def LiveRange.coverage (r : LiveRange T) : Option Interval :=
  match r.occurrences with
  | [] => none
  | d :: uses =>
    some ⟨d.minimumCoverage.start, (uses.getLast?.getD d).minimumCoverage.stop⟩

def LiveRangeScan.anchors (s : LiveRangeScan T) : List OccurrenceAnchor :=
  s.liveRanges.flatMap fun r => r.occurrences.map (·.anchor)

/-- Connection checks only need the position and allocation type of each endpoint. -/
def LiveRangeScan.endpoint (s : LiveRangeScan T) (anchor : OccurrenceAnchor) :
    Option (Position × T.AllocationType) :=
  s.liveRanges.findSome? fun r =>
    (r.occurrences.find? (·.anchor == anchor)).map fun o => (o.position, r.allocationType)

def Connection.valid (s : LiveRangeScan T) : Connection → Bool
  | .blockEdge e i id =>
    match s.endpoint (.edgeArgument e i), s.endpoint (.result id) with
    | some (p, t), some (q, u) => t == u && p == early p && q == late q
    | _, _ => false
  | .sameAsInput id i =>
    match s.endpoint (.operand id i), s.endpoint (.result id) with
    | some (p, t), some (q, u) => t == u && p == early p && q == late p
    | _, _ => false

/-- Resolve positions once per edge binding before comparing bindings.
    Connection.valid separately rejects missing or ill-typed endpoints. -/
structure EdgeBinding where
  edge : BlockEdgeId
  argument : OccurrenceAnchor
  parameter : OccurrenceAnchor
  exitPosition : Position
  entryPosition : Position

def LiveRangeScan.edgeBindings (s : LiveRangeScan T) : List EdgeBinding :=
  s.connections.filterMap fun
    | .sameAsInput .. => none
    | .blockEdge e i id => do
      let x := OccurrenceAnchor.edgeArgument e i
      let y := OccurrenceAnchor.result id
      let (p, _) ← s.endpoint x
      let (q, _) ← s.endpoint y
      return ⟨e, x, y, p, q⟩

/-- Each arm has its own parallel assignment. All pairs on one arm
    use the same exit and entry, with distinct arguments and parameters. -/
abbrev EdgeBinding.compatible (x y : EdgeBinding) : Prop :=
  x.edge ≠ y.edge ∨ (x.argument ≠ y.argument ∧ x.parameter ≠ y.parameter ∧
    x.exitPosition = y.exitPosition ∧ x.entryPosition = y.entryPosition)

def LiveRangeScan.reusedResults (s : LiveRangeScan T) : List InstructionId :=
  s.connections.filterMap fun
    | .sameAsInput id _ => some id
    | .blockEdge .. => none

/-- Compare occurrences from different bundles without erasing any fields. -/
abbrev Entry (T : Target) := (t : T.AllocationType) × Occurrence T t

def LiveRange.entries (r : LiveRange T) : List (Entry T) :=
  r.occurrences.map fun o => ⟨r.allocationType, o⟩

def LiveRangeScan.fixedCells (s : LiveRangeScan T) : List T.ProgramStorage :=
  (s.liveRanges.flatMap LiveRange.entries).filterMap fun e =>
    match e.2.requirement with
    | .fixedLocation (.stack cell) => some (T.stackStorage cell)
    | _ => none

/-- Referenced cells must be identical or disjoint, even across disjoint lifetimes. -/
abbrev LiveRangeScan.FixedAlias (a : AllocationTarget T) (s : LiveRangeScan T) : Prop :=
  ∀ x ∈ s.fixedCells, ∀ y ∈ s.fixedCells,
    a.interferes (.program x) (.program y) → x = y

abbrev WellFormed (a : AllocationTarget T) (s : LiveRangeScan T) : Prop :=
  (∀ r ∈ s.liveRanges, WellFormedRange a r) ∧ s.anchors.Nodup ∧
  (∀ c ∈ s.connections, c.valid s = true) ∧
  s.edgeBindings.Pairwise EdgeBinding.compatible ∧ s.reusedResults.Nodup ∧
  s.FixedAlias a

end CloverJIT.Allocation
