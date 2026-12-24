import CloverJIT.Allocation.Strategy

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {bs : Array (Bundle T)}

/-- Freshness depends only on assigned slot IDs, so skip coverage computation. -/
def Assignment.usedSlots (s : Assignment bs) : List SpillSlotId :=
  (List.finRange bs.size).flatMap fun i =>
    (s.slices i).filterMap fun x => match x.location with
      | some (.spill id) => some id
      | _ => none

namespace ReferenceStrategy

/-- Scan in bundle order, then in current slice order. -/
def select (s : Assignment bs) (h : s.Unfinished) : {sl // s.Unassigned sl} :=
  let pending := fun i => (s.slices i).any fun x => x.location.isNone
  match eq : (List.finRange bs.size).find? pending with
  | none => False.elim (by
      obtain ⟨i, hi, yes⟩ := List.any_eq_true.mp h
      exact List.find?_eq_none.mp eq i hi yes)
  | some i =>
    let n := (s.slices i).findIdx fun x => x.location.isNone
    ⟨⟨i, n⟩, by
      have yes : pending i := List.find?_some eq
      unfold pending at yes
      have lt : n < (s.slices i).length :=
        List.findIdx_lt_length_of_exists (List.any_eq_true.mp yes)
      change (s.slices i)[n]?.any (fun x => x.location.isNone) = true
      rw [List.getElem?_eq_getElem lt]
      exact List.findIdx_getElem (w := lt)⟩

def physical (a : AllocationTarget T) (xs : List (Occurrence T ty)) :
    List (ProgramLocation T ty) :=
  match xs.findSome? (fun o => match o.requirement with
    | .fixedLocation loc => some loc
    | _ => none) with
  | some loc => [loc]
  | none => a.candidates ty

def spillable (xs : List (Occurrence T ty)) : Bool :=
  xs.all fun o => match o.requirement with
    | .anyLocation => true
    | _ => false

/-- Probe in target order. Compute a fresh spill ID only on the spill
    path. The last fallback needs just one cut witness. -/
def probe (a : AllocationTarget T) (w : Weight T) (s : Assignment bs) (sl : SliceId bs.size) :
    Option (PermittedStep a w s sl) :=
  match (s.slices sl.bundle).drop sl.index with
  | [] => none
  | x :: rest =>
    let os := bs[sl.bundle].occurrences
    let xs := x.selected os
    match (physical a xs).findSome? (fun loc => s.tryStep a w sl (.place (.physical loc))) with
    | some step => some step
    | none =>
      if spillable xs then
        s.tryStep a w sl (.place (.spill (freshSlot T bs[sl.bundle].allocationType s.usedSlots)))
      else
        let out := x.outgoing (rest.head?.bind Slice.incoming)
        (x.findCut os out).bind fun c => s.tryStep a w sl (.split c)

end ReferenceStrategy
end CloverJIT.Allocation
