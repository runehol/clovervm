import CloverJIT.Allocation.Strategy

namespace CloverJIT.Allocation

/-- Frame layout interprets logical spill slots at the bundle's type. -/
abbrev FrameLayout (T : Target) := (ty : T.AllocationType) → SpillSlotId → T.StackAccess ty

abbrev PhysicalLocation (T : Target) := Σ ty : T.AllocationType, ProgramLocation T ty

abbrev OccurrenceAssignments (T : Target) := List (OccurrenceAnchor × PhysicalLocation T)

/-- Each key has one list of simultaneous transfers. Destination uniqueness
    is a separate obligation when converting to ParallelTransfer. -/
structure Publication (T : Target) where
  occurrences : OccurrenceAssignments T
  splits : List (Position × List (Transfer T))
  edges : List (BlockEdgeId × List (Transfer T))

variable {T : Target} {ty : T.AllocationType} {bs : Array (Bundle T)}

def Location.project (frame : FrameLayout T) : Location T ty → ProgramLocation T ty
  | .physical loc => loc
  | .spill id => .stack (frame ty id)

def Assignment.occurrenceAssignments (s : Assignment bs) (frame : FrameLayout T) :
    OccurrenceAssignments T :=
  (List.finRange bs.size).flatMap fun i =>
    (s.slices i).flatMap fun x =>
      match x.location with
      | none => []
      | some loc => (x.selected bs[i].occurrences).map fun o =>
          (o.anchor, ⟨bs[i].allocationType, loc.project frame⟩)

namespace Publication

variable {K : Type}

/-- Drop identities only after projection, comparing storage, not access metadata. -/
def move (key : K) (src dst : ProgramLocation T ty) : Option (K × Transfer T) :=
  if src.storage = dst.storage then none else some (key, ⟨ty, dst, src⟩)

def receive (frame : FrameLayout T) (source : Option (Slice T ty)) (x : Slice T ty) :
    Option (Position × Transfer T) := do
  let p ← x.incoming
  let src ← (← source).location
  let dst ← x.location
  move p (src.project frame) (dst.project frame)

/-- Read before replacing the source. An empty slice can receive at P
    and supply Q. Repeated receipts at P keep the same source. -/
def splitMovesAux (frame : FrameLayout T) (source : Option (Slice T ty))
    (acc : List (Position × Transfer T)) :
    List (Slice T ty) → List (Position × Transfer T)
  | [] => acc.reverse
  | x :: xs =>
    let acc' := match receive frame source x with
      | none => acc
      | some m => m :: acc
    let out := x.outgoing (xs.head?.bind Slice.incoming)
    splitMovesAux frame (if out.isSome then some x else source) acc' xs

def splitMoves (frame : FrameLayout T) (xs : List (Slice T ty)) :=
  splitMovesAux frame none [] xs

/-- Resolve the whole binding before testing for a physical identity. -/
@[inline] def edgeTransfer (table : OccurrenceAssignments T) :
    Connection → Option (BlockEdgeId × Transfer T)
  | .sameAsInput .. => none
  | .blockEdge e arg param => do
    let ⟨t, src⟩ ← table.lookup (.edgeArgument e arg)
    let ⟨u, dst⟩ ← table.lookup (.result param)
    if eq : t = u then some (e, ⟨u, dst, eq ▸ src⟩) else none

def edgeMove (table : OccurrenceAssignments T) (c : Connection) :=
  (edgeTransfer table c).filter fun (_, m) => decide (m.src.storage ≠ m.dst.storage)

/-- Group across bundles and allocation types. Empty phases have no key. -/
def group [DecidableEq K] (moves : List (K × Transfer T)) : List (K × List (Transfer T)) :=
  (moves.map Prod.fst).eraseDups.map fun k =>
    (k, moves.filterMap fun (key, m) => if k = key then some m else none)

end Publication

open Publication in
/-- The erased premises tie edge lookup to the scan used for packing.
    Only the assignment, frame layout and connections are read at runtime. -/
def Assignment.publish (s : Assignment bs) (frame : FrameLayout T)
    {a : AllocationTarget T} {scan : LiveRangeScan T} (_ : WellFormed a scan)
    (_ : PackingCorrect a scan bs) (_ : s.Partitioned) (_ : s.Complete) : Publication T :=
  let table := s.occurrenceAssignments frame
  let splits := (List.finRange bs.size).flatMap fun i => splitMoves frame (s.slices i)
  ⟨table, group splits, group (scan.connections.filterMap (edgeMove table))⟩

end CloverJIT.Allocation
