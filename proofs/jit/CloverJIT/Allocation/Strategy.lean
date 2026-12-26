import CloverJIT.Allocation.Place
import CloverJIT.Allocation.PackingProofs

namespace CloverJIT.Allocation

/-- The index refers to the current slice list. Replay resolves it anew
    after each split, even for slices with equal occurrence indices. -/
structure SliceId (bundleCount : Nat) where
  bundle : Fin bundleCount
  index : Nat
  deriving DecidableEq, Repr

inductive Action (T : Target) (ty : T.AllocationType) where
  | place (loc : Location T ty)
  | split (cut : Cut)

variable {T : Target} {bs : Array (Bundle T)}

namespace Assignment

abbrev Unassigned (s : Assignment bs) (sl : SliceId bs.size) : Prop :=
  (s.slices sl.bundle)[sl.index]?.any (fun x => x.location.isNone) = true

abbrev Unfinished (s : Assignment bs) : Prop :=
  (List.finRange bs.size).any (fun i => (s.slices i).any fun x => x.location.isNone) = true

abbrev Complete (s : Assignment bs) : Prop := ¬ s.Unfinished

def applyAction (s : Assignment bs) (a : AllocationTarget T) (w : Weight T)
    (sl : SliceId bs.size) : Action T bs[sl.bundle].allocationType → Option (Assignment bs)
  | .place loc => s.place a w sl.bundle sl.index loc
  | .split cut => s.split sl.bundle sl.index cut

end Assignment

/-- The proof is erased. Both the action and its computed successor remain
    available to the allocation loop. -/
structure PermittedStep (a : AllocationTarget T) (w : Weight T)
    (s : Assignment bs) (sl : SliceId bs.size) where
  action : Action T bs[sl.bundle].allocationType
  successor : Assignment bs
  produced : s.applyAction a w sl action = some successor

/-- Run the requested operation once. Failure of this probe alone does
    not justify a blocked decision. -/
def Assignment.tryStep (s : Assignment bs) (a : AllocationTarget T) (w : Weight T)
    (sl : SliceId bs.size) (action : Action T bs[sl.bundle].allocationType) :
    Option (PermittedStep a w s sl) :=
  match h : s.applyAction a w sl action with
  | none => none
  | some t => some ⟨action, t, h⟩

/-- A trace retains only the selected ID and action, independent of the
    source and successor assignments. -/
structure StepRecord (bs : Array (Bundle T)) where
  selected : SliceId bs.size
  action : Action T bs[selected.bundle].allocationType

variable {a : AllocationTarget T} {w : Weight T} {s : Assignment bs} {sl : SliceId bs.size}

def PermittedStep.record (step : PermittedStep a w s sl) : StepRecord bs :=
  ⟨sl, step.action⟩

def StepRecord.replay (r : StepRecord bs) (s : Assignment bs) (a : AllocationTarget T)
    (w : Weight T) := s.applyAction a w r.selected r.action

inductive Decision (a : AllocationTarget T) (w : Weight T) (s : Assignment bs)
    (sl : SliceId bs.size) where
  | step (next : PermittedStep a w s sl)
  | blocked (proof : ¬ Nonempty (PermittedStep a w s sl))

/-- Packing supplies the immutable bundle facts once. Both decisions
    operate on the current assignment with the same target and weight. -/
structure Strategy (a : AllocationTarget T) (w : Weight T) (bs : Array (Bundle T)) where
  wellFormed : ∀ b ∈ bs, WellFormedBundle a b
  select : (s : Assignment bs) → s.Valid a → s.Unfinished → {sl // s.Unassigned sl}
  choose : (s : Assignment bs) → s.Valid a → (sl : SliceId bs.size) →
    s.Unassigned sl → Decision a w s sl

end CloverJIT.Allocation
