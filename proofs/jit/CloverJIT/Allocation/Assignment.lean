import CloverJIT.Allocation.Packing

namespace CloverJIT.Allocation

/-- Indices select a half-open interval in the immutable occurrence list.
    Only the incoming point is stored. -/
structure Slice (T : Target) (ty : T.AllocationType) where
  beginIdx : Nat
  endIdx : Nat
  incoming : Option Position
  location : Option (Location T ty)

/-- Indexing by the packed bundle keeps every slice's location at the
    bundle's allocation type, including when the slice has no occurrences. -/
structure Assignment {T : Target} (bundles : Array (Bundle T)) where
  slices : (i : Fin bundles.size) → List (Slice T bundles[i].allocationType)

variable {T : Target} {ty : T.AllocationType}

/-- The earliest boundary at which a cut may follow this occurrence. -/
def Occurrence.orderPosition (o : Occurrence T ty) : Position :=
  match o.kind with
  | .use => early o.position
  | .defn => next o.position

namespace Slice

def whole (b : Bundle T) : Slice T b.allocationType :=
  ⟨0, b.occurrences.length, none, none⟩

def selected (s : Slice T ty) (os : List (Occurrence T ty)) :=
  (os.drop s.beginIdx).take (s.endIdx - s.beginIdx)

/-- A run of destinations sharing a point has only one source, immediately
    before the run. A missing successor supplies no outgoing point. -/
def outgoing (s : Slice T ty) (successor : Option Position) : Option Position :=
  if s.incoming = successor then none else successor

def withOutgoing : List (Slice T ty) → List (Slice T ty × Option Position)
  | [] => []
  | s :: rest => (s, s.outgoing (rest.head?.bind Slice.incoming)) :: withOutgoing rest

def positions (os : List (Occurrence T ty)) (s : Slice T ty) : List Position :=
  s.incoming.toList ++ (s.selected os).map Occurrence.orderPosition

/-- An empty slice carries a value between transfers. Otherwise its first
    occurrence either reads an incoming value or defines a new one. -/
def endpoints (os : List (Occurrence T ty)) (s : Slice T ty) (out : Option Position) : Bool :=
  if s.beginIdx = s.endIdx then s.incoming.isSome && out.isSome
  else match os[s.beginIdx]? with
    | none => false
    | some o => s.incoming.isSome == (o.kind == .use)

end Slice

/-- Matching the two index lists checks the first and last boundaries
    and every adjacent pair. Equal indices allow empty slices. -/
def ValidPartition (b : Bundle T) (ss : List (Slice T b.allocationType)) : Prop :=
  ss.isEmpty = false ∧
  (0 :: ss.map Slice.endIdx) = ss.map Slice.beginIdx ++ [b.occurrences.length] ∧
  (ss.head?.bind Slice.incoming) = none ∧
  (∀ s ∈ ss, s.beginIdx ≤ s.endIdx ∧ ∀ p ∈ s.incoming.toList, p % 2 = 0) ∧
  (∀ pair ∈ Slice.withOutgoing ss, Slice.endpoints b.occurrences pair.1 pair.2 = true) ∧
  (ss.flatMap (Slice.positions b.occurrences)).Pairwise (· ≤ ·)

instance (b : Bundle T) (ss : List (Slice T b.allocationType)) :
    Decidable (ValidPartition b ss) := by
  unfold ValidPartition
  infer_instance

namespace Assignment

def initial (bundles : Array (Bundle T)) : Assignment bundles where
  slices i := [Slice.whole bundles[i]]

variable {bundles : Array (Bundle T)}

/-- Structural validity is independent of location eligibility and conflicts. -/
abbrev Partitioned (s : Assignment bundles) : Prop :=
  ∀ i : Fin bundles.size, ValidPartition bundles[i] (s.slices i)

abbrev AllUnassigned (s : Assignment bundles) : Prop :=
  ∀ i : Fin bundles.size, ∀ sl ∈ s.slices i, sl.location = none

end Assignment
end CloverJIT.Allocation
