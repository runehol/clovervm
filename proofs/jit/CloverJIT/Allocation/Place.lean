import CloverJIT.Allocation.Splittability

namespace CloverJIT.Allocation

/-- Fixed for the entire run. Neither assignments nor pending work are
    inputs to the strategy's rank-zero weight function. -/
abbrev Weight (T : Target) :=
  {ty : T.AllocationType} → List (Occurrence T ty) → List Interval → Nat

structure Priority where
  rank : Nat
  weight : Nat
  deriving Repr, DecidableEq

abbrev Priority.lower (x y : Priority) :=
  x.rank < y.rank ∨ (x.rank = y.rank ∧ x.weight < y.weight)

variable {T : Target} {ty : T.AllocationType}

def Occurrence.rank (o : Occurrence T ty) : Nat :=
  match o.requirement with
  | .fixedLocation _ => 3
  | .anyRegister => if o.minimumCoverage.length = 2 then 2 else 1
  | .anyLocation => 0

/-- Only a nonempty unsplittable slice has a mandatory occurrence.
    Its sole occurrence determines its entire minimum coverage. -/
def Slice.rank (x : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) : Nat :=
  if x.splittable os out || x.beginIdx == x.endIdx then 0
  else (os[x.beginIdx]?.map Occurrence.rank).getD 0

def Slice.priority (x : Slice T ty) (w : Weight T) (os : List (Occurrence T ty))
    (out : Option Position) : Priority :=
  let r := x.rank os out
  ⟨r, if r = 0 then w (x.selected os) (x.coverage os out) else 0⟩

/-- A slice paired with its derived outgoing point, as in Slice.withOutgoing. -/
abbrev SliceEntry (T : Target) (ty : T.AllocationType) := Slice T ty × Option Position

namespace SliceEntry

def atLocation (e : SliceEntry T ty) (os : List (Occurrence T ty)) (loc : Location T ty) :
    Occupant T := ⟨ty, loc, e.1.coverage os e.2⟩

def occupant (os : List (Occurrence T ty)) (e : SliceEntry T ty) :=
  e.1.location.map (e.atLocation os)

def setLocation (e : SliceEntry T ty) (loc : Option (Location T ty)) : SliceEntry T ty :=
  ({ e.1 with location := loc }, e.2)

def victim (a : AllocationTarget T) (incoming : Occupant T) (os : List (Occurrence T ty))
    (e : SliceEntry T ty) : Bool :=
  (occupant os e).any (incoming.conflicts a)

def evict (a : AllocationTarget T) (incoming : Occupant T) (os : List (Occurrence T ty))
    (e : SliceEntry T ty) : SliceEntry T ty :=
  if victim a incoming os e then e.setLocation none else e

end SliceEntry

namespace Assignment

variable {bs : Array (Bundle T)}

def entries (s : Assignment bs) (i : Fin bs.size) : List (SliceEntry T bs[i].allocationType) :=
  Slice.withOutgoing (s.slices i)

/-- Freshness depends only on assigned slot IDs, so skip coverage computation. -/
def usedSlots (s : Assignment bs) : List SpillSlotId :=
  (List.finRange bs.size).flatMap fun i =>
    (s.slices i).filterMap fun x => match x.location with
      | some (.spill id) => some id
      | _ => none

/-- Reuse an existing slot or append the next slot of this width. -/
def canonicalPlacement (s : Assignment bs) : Location T ty → Bool
  | .physical _ => true
  | .spill id =>
    let used := s.usedSlots
    decide (id ∈ used ∨ id = freshSlot T ty used)

/-- Ordinary spill slots must be free. A fixed stack cell follows the
    same strict priority rule as a register. -/
def permits (s : Assignment bs) (a : AllocationTarget T) (w : Weight T)
    (incoming : Occupant T) (p : Priority) : Bool :=
  s.canonicalPlacement incoming.location && (List.finRange bs.size).all fun j =>
    (s.entries j).all fun e =>
      !e.victim a incoming bs[j].occurrences ||
        match incoming.location with
        | .spill _ => false
        | .physical _ => decide ((e.1.priority w bs[j].occurrences e.2).lower p)

/-- Compute the update against a single snapshot. The selected entry
    replaces a pending slice, and only conflicting occupants are cleared. -/
def install (s : Assignment bs) (a : AllocationTarget T) (i : Fin bs.size)
    (pre post : List (SliceEntry T bs[i].allocationType))
    (e : SliceEntry T bs[i].allocationType) (loc : Location T bs[i].allocationType) :
    Assignment bs :=
  let incoming := e.atLocation bs[i].occurrences loc
  let clear := SliceEntry.evict a incoming bs[i].occurrences
  let others : Assignment bs := ⟨fun j =>
    ((s.entries j).map (SliceEntry.evict a incoming bs[j].occurrences)).map Prod.fst⟩
  others.replace i ((pre.map clear ++ e.setLocation (some loc) :: post.map clear).map Prod.fst)

private abbrev Row (bs : Array (Bundle T)) :=
  (j : Fin bs.size) × List (Slice T bs[j].allocationType)

private def rows (s : Assignment bs) : Array (Row bs) :=
  ((List.finRange bs.size).map fun i => ⟨i, s.slices i⟩).toArray

private theorem row_at (s : Assignment bs) (i : Fin bs.size) :
    s.rows[i.val]'(by simp [rows]) = (⟨i, s.slices i⟩ : Row bs) := by
  simp only [rows, List.getElem_toArray, List.getElem_map]
  rw [List.getElem_finRange]
  rfl

private def asRow (i : Fin bs.size) (row : Row bs) (h : row.1 = i) :
    List (Slice T bs[i].allocationType) := h ▸ row.2

/-- Evaluate every bundle once after a successful placement. Keeping the
    update as a function would replay earlier evictions on every probe. -/
def snapshot (s : Assignment bs) : Assignment bs :=
  let table := s.rows
  ⟨fun i => asRow i (table[i.val]'(by simp [table, rows])) (congrArg Sigma.fst (s.row_at i))⟩

theorem snapshot_eq (s : Assignment bs) : s.snapshot = s := by
  apply congrArg Assignment.mk
  funext i
  have h : ∀ row : Row bs, ∀ eq : row = ⟨i, s.slices i⟩,
      asRow i row (congrArg Sigma.fst eq) = s.slices i := by
    intro row eq
    subst row
    rfl
  exact h _ (s.row_at i)

def place (s : Assignment bs) (a : AllocationTarget T) (w : Weight T)
    (i : Fin bs.size) (n : Nat) (loc : Location T bs[i].allocationType) :
    Option (Assignment bs) :=
  match (s.entries i).drop n with
  | [] => none
  | e :: post =>
    if e.1.location.isNone && e.1.accepts a bs[i].occurrences loc &&
        s.permits a w (e.atLocation bs[i].occurrences loc)
          (e.1.priority w bs[i].occurrences e.2) then
      some (s.install a i ((s.entries i).take n) post e loc).snapshot
    else none

end Assignment
end CloverJIT.Allocation
