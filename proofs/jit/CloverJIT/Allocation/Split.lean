import CloverJIT.Allocation.Validity

namespace CloverJIT.Allocation

/-- An index in the immutable bundle and, within one value, the boundary
    where the right child receives it. -/
structure Cut where
  index : Nat
  transfer : Option Position
  deriving DecidableEq, Repr

variable {T : Target} {ty : T.AllocationType}

namespace Slice

def left (s : Slice T ty) (c : Cut) : Slice T ty :=
  { s with endIdx := c.index, location := none }

def right (s : Slice T ty) (c : Cut) : Slice T ty :=
  { s with beginIdx := c.index, incoming := c.transfer, location := none }

/-- At an outer index the adjacent transfer must be strictly earlier
    or later. Between occurrences the bounds are inclusive, allowing
    several destinations to receive at the same boundary. -/
def LegalCut (s : Slice T ty) (os : List (Occurrence T ty))
    (out : Option Position) (c : Cut) : Prop :=
  s.location.isNone ∧ s.beginIdx ≤ c.index ∧ c.index ≤ s.endIdx ∧
  match c.transfer with
  | none => s.beginIdx < c.index ∧ c.index < s.endIdx ∧
      (os[c.index]?.map Occurrence.kind) = some .defn
  | some p => p % 2 = 0 ∧
      (if c.index = s.beginIdx then s.incoming.any (· < p) = true
       else os[c.index - 1]?.any (fun o => o.orderPosition ≤ p) = true) ∧
      (if c.index = s.endIdx then out.any (p < ·) = true
       else os[c.index]?.any (fun o => o.kind == .use && decide (p ≤ o.orderPosition)) = true)

instance (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) (c : Cut) :
    Decidable (s.LegalCut os out c) := by
  unfold LegalCut
  cases c.transfer <;> infer_instance

end Slice

namespace Assignment

variable {bs : Array (Bundle T)}

/-- Replace the slice list of one bundle, preserving its allocation type. -/
def replace (s : Assignment bs) (i : Fin bs.size)
    (ss : List (Slice T bs[i].allocationType)) : Assignment bs where
  slices j := if h : i = j then h ▸ ss else s.slices j

/-- A slice is addressed by its current list index, since multiple empty
    slices can have the same occurrence indices. -/
def split (s : Assignment bs) (i : Fin bs.size) (n : Nat) (c : Cut) :
    Option (Assignment bs) :=
  match (s.slices i).drop n with
  | [] => none
  | x :: post =>
    let out := x.outgoing (post.head?.bind Slice.incoming)
    if x.LegalCut bs[i].occurrences out c then
      some (s.replace i ((s.slices i).take n ++ x.left c :: x.right c :: post))
    else none

end Assignment
end CloverJIT.Allocation
