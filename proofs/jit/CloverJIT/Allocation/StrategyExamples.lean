import CloverJIT.Allocation.StrategyProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def weight : Weight target := fun _ _ => 0
private abbrev bundles : Array (Bundle target) := #[⟨.gpr64Raw, [param, input, result]⟩]
private def start := Assignment.initial bundles
private abbrev first : SliceId bundles.size := ⟨0, 0⟩
private abbrev second : SliceId bundles.size := ⟨0, 1⟩

example : (Assignment.initial (T := target) #[]).Complete := by decide
example : start.Unfinished := by decide
example : start.Unassigned first := by decide
example : ¬ start.Unassigned second := by decide
#guard (start.tryStep machine weight second (.split ⟨1, some 2⟩)).isNone

-- A failed probe does not justify blocking the slice.
example : Nonempty (PermittedStep machine weight start first) := by
  let action : Action target .gpr64Raw := .split ⟨2, none⟩
  have ok : (start.tryStep machine weight first action).isSome := by decide +revert
  exact ⟨Option.get _ ok⟩

#guard (start.tryStep machine weight first (.place (.spill ⟨8, 0⟩))).isNone

-- Select the new right child, then split the left child. Index 1 now
-- names the input, while the assigned result has moved to index 2.
private def trace : Option (List (StepRecord bundles)) := do
  let a ← start.tryStep machine weight first (.split ⟨2, none⟩)
  let b ← a.successor.tryStep machine weight second (.place (.physical (.reg ⟨0⟩)))
  let c ← b.successor.tryStep machine weight first (.split ⟨1, some 2⟩)
  let d ← c.successor.tryStep machine weight second (.place (.physical (.reg ⟨0⟩)))
  let e ← d.successor.tryStep machine weight first (.place (.spill ⟨8, 0⟩))
  return [a.record, b.record, c.record, d.record, e.record]

private def replay (records : List (StepRecord bundles)) :=
  records.foldlM (fun s r => r.replay s machine weight) start

#guard trace.any fun records => records.map (·.selected) == [first, second, first, second, first]
#guard trace.any fun records => records.map (fun r => match r.action with
  | .split c => some c
  | .place _ => none) == [some ⟨2, none⟩, none, some ⟨1, some 2⟩, none, none]

#guard (trace.bind replay).any fun s =>
  decide (s.Complete ∧ s.Valid machine) &&
  s.occupants.map Occupant.coverage == [[⟨1, 2⟩], [⟨2, 3⟩], [⟨3, 4⟩]]
#guard trace.any fun records => (replay (records.drop 1)).isNone
#guard trace.any fun records => (replay (records.take 4)).any fun s =>
  decide (s.Unfinished ∧ s.Unassigned first ∧ ¬ s.Unassigned second)

-- A record can be replayed only when its operation is still legal.
#guard (trace.bind replay).any fun s =>
  (s.tryStep machine weight first (.place (.spill ⟨8, 1⟩))).isNone

end CloverJIT.Allocation.Examples
