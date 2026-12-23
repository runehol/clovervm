import CloverJIT.Allocation.Split

namespace CloverJIT.Allocation.Slice

variable {T : Target} {ty : T.AllocationType}

/-- A fallback for the strategy, independent of the current assignment.
    At most one occurrence lookup, constant time with indexed storage.
    For a singleton, prefer cutting before a use to cutting after it.
    A definition has no incoming point, so only the latter can apply. -/
def findCut (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) :
    Option Cut :=
  if s.beginIdx = s.endIdx then
    match s.incoming, out with
    | some p, some q => if p + 2 < q then some ⟨s.beginIdx, some (p + 2)⟩ else none
    | _, _ => none
  else if s.beginIdx + 1 < s.endIdx then
    let k := s.beginIdx + 1
    os[k]?.map fun o => ⟨k, if o.kind = .defn then none else some o.orderPosition⟩
  else
    os[s.beginIdx]?.bind fun o =>
      if s.incoming.any (· < o.orderPosition) then some ⟨s.beginIdx, some o.orderPosition⟩
      else if out.any (o.orderPosition < ·) then some ⟨s.endIdx, some o.orderPosition⟩
      else none

def splittable (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) : Bool :=
  (s.findCut os out).isSome

theorem findCut_location (s : Slice T ty) (os : List (Occurrence T ty))
    (out : Option Position) (loc : Option (Location T ty)) :
    ({ s with location := loc } : Slice T ty).findCut os out = s.findCut os out := rfl

end CloverJIT.Allocation.Slice
