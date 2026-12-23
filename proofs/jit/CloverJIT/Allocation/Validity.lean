import CloverJIT.Allocation.Assignment
import CloverJIT.Allocation.Feasibility

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType}

/-- Physical occupancy begins at one event. The event need not have
    produced a readable value yet. -/
inductive Origin where
  | incoming (point : Position)
  | definition (anchor : OccurrenceAnchor) (position : Position)
  deriving DecidableEq, Repr

def Origin.start : Origin → Position
  | .incoming p | .definition _ p => p

structure Run where
  origin : Origin
  stop : Position
  deriving DecidableEq, Repr

def Run.interval (r : Run) : Interval := ⟨r.origin.start, r.stop⟩

def Run.extend (r : Run) (p : Position) : Run := { r with stop := max r.stop p }

def Run.defined (o : Occurrence T ty) : Run :=
  ⟨.definition o.anchor o.position, o.minimumCoverage.stop⟩

/-- A definition closes the preceding interval without filling the gap.
    Only the last interval can be extended by the outgoing transfer. -/
def Run.scan (out : Option Position) (r : Run) : List (Occurrence T ty) → List Run
  | [] => [r.extend (out.getD r.stop)]
  | o :: os => match o.kind with
    | .use => scan out (r.extend o.minimumCoverage.stop) os
    | .defn => r :: scan out (defined o) os

def Slice.runs (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) :=
  match s.incoming, s.selected os with
  | some p, xs => Run.scan out ⟨.incoming p, p⟩ xs
  | none, d :: xs => Run.scan out (Run.defined d) xs
  | none, [] => [] -- excluded by the endpoint checks

def Slice.coverage (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) :=
  (s.runs os out).map Run.interval

/-- Fixed locations are compared by storage at the slice's allocation type. -/
def LocationRequirement.accepts (a : AllocationTarget T) :
    LocationRequirement T ty → Location T ty → Bool
  | .anyLocation, _ => true
  | .anyRegister, .physical (.reg r) => decide (T.registerStorage r ∈ a.registerStorage ty)
  | .fixedLocation x, .physical y => decide (x.storage = y.storage)
  | _, _ => false

/-- Only an explicit fixed requirement can select a non-pool register
    or fixed stack cell. Logical spills must occupy a whole slot. -/
def Slice.accepts (s : Slice T ty) (a : AllocationTarget T) (os : List (Occurrence T ty))
    (loc : Location T ty) : Bool :=
  let xs := s.selected os
  let suitable := match loc with
    | .spill id => id.size == a.slotSize ty
    | .physical p => a.validFixed p &&
        ((match p with
          | .reg r => decide (T.registerStorage r ∈ a.registerStorage ty)
          | .stack _ => false) ||
        xs.any fun x => match x.requirement with
          | .fixedLocation _ => true
          | _ => false)
  suitable && xs.all fun o => o.requirement.accepts a loc

def Location.interferes {u : T.AllocationType} (a : AllocationTarget T) :
    Location T ty → Location T u → Bool
  | .physical x, .physical y => decide (a.interferes (.program x.storage) (.program y.storage))
  | .spill x, .spill y => x == y
  | _, _ => false

/-- Package the type with the location to compare occupants across bundles. -/
structure Occupant (T : Target) where
  ty : T.AllocationType
  location : Location T ty
  coverage : List Interval

def Occupant.conflicts (a : AllocationTarget T) (x y : Occupant T) : Bool :=
  Location.interferes a x.location y.location &&
    x.coverage.any fun i => y.coverage.any fun j => decide (i.overlaps j)

namespace Assignment

variable {bs : Array (Bundle T)}

def occupants (s : Assignment bs) : List (Occupant T) :=
  (List.finRange bs.size).flatMap fun i =>
    (Slice.withOutgoing (s.slices i)).filterMap fun (sl, out) =>
      sl.location.map fun loc => ⟨_, loc, sl.coverage bs[i].occurrences out⟩

abbrev LocationsLegal (a : AllocationTarget T) (s : Assignment bs) : Prop :=
  ∀ i : Fin bs.size, ∀ sl ∈ s.slices i, ∀ loc ∈ sl.location.toList,
    sl.accepts a bs[i].occurrences loc = true

abbrev ConflictFree (a : AllocationTarget T) (s : Assignment bs) : Prop :=
  s.occupants.Pairwise fun x y => x.conflicts a y = false

abbrev Valid (a : AllocationTarget T) (s : Assignment bs) : Prop :=
  s.Partitioned ∧ s.LocationsLegal a ∧ s.ConflictFree a

end Assignment
end CloverJIT.Allocation
