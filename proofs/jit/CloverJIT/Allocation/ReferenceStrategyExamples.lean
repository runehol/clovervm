import CloverJIT.Allocation.ReferenceStrategyProofs
import CloverJIT.Allocation.FeasibilityExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def weight : Weight target := fun _ _ => 0

/-- Test one decision at a time without assuming feasibility or running an
    allocation loop. Distinguish a justified block from a completed state. -/
private inductive Outcome (bs : Array (Bundle target)) where
  | complete
  | blocked (id : SliceId bs.size)
  | step (record : StepRecord bs) (after : Assignment bs) (valid : after.Valid machine)

private def observe {scan : LiveRangeScan target} (wf : WellFormed machine scan)
    (s : Assignment (pack scan [])) (valid : s.Valid machine) : Outcome (pack scan []) :=
  let strategy := Strategy.reference machineLaws (pack_correct machine scan wf []).valid weight
  if h : s.Unfinished then
    let ⟨id, pending⟩ := strategy.select s valid h
    match strategy.choose s valid id pending with
    | .blocked _ => .blocked id
    | .step step => .step step.record step.successor (step.preserves_valid machineLaws valid)
  else .complete

private def first (scan : LiveRangeScan target) (wf : WellFormed machine scan) :=
  observe wf (Assignment.initial _) (Assignment.initial_valid (pack_correct machine scan wf []).valid)

private def atReg {bs : Array (Bundle target)} (record : StepRecord bs) (n : Fin 8) :=
  match record.action with
  | .place (.physical (.reg r)) => r.index == n
  | _ => false

#guard match first ⟨[], []⟩ (by decide) with
  | .complete => true
  | _ => false

private def cell : Occ := { param with requirement := .fixedLocation (.stack ⟨16⟩) }
#guard match first ⟨[range [cell]], []⟩ (by decide) with
  | .step r _ _ => match r.action with
    | .place (.physical (.stack x)) => x.byteOffset == 16
    | _ => false
  | _ => false

-- The fixed register is not the first register in target order.
#guard match first ⟨[range [fixed param 3]], []⟩ (by decide) with
  | .step r _ _ => atReg r 3
  | _ => false

-- The temporary cannot evict the fixed clobber in x0. Skip the assigned
-- first bundle and choose the next available register.
private def fallback : LiveRangeScan target := ⟨[range [clobber], range [temp]], []⟩
#guard Id.run do
  let .step r s h := first fallback (by decide) | return false
  let .step next t _ := observe (scan := fallback) (by decide) s h | return false
  return atReg r 0 && next.selected.bundle.val == 1 && atReg next 1 && decide t.Complete

-- Reverse the order. Now the clobber evicts the already placed temporary.
private def eviction : LiveRangeScan target := ⟨[range [temp], range [clobber]], []⟩
#guard Id.run do
  let .step r s h := first eviction (by decide) | return false
  let .step next t _ := observe (scan := eviction) (by decide) s h | return false
  return atReg r 0 && atReg next 0 && decide t.Unfinished &&
    t.occupants.map Occupant.coverage == [[⟨3, 4⟩]]

-- Two mandatory definitions on the same register at the same position.
private def impossible : LiveRangeScan target :=
  ⟨[range [clobber], range [fixed result 0]], []⟩
example : ¬ Feasible machine impossible := by decide
#guard Id.run do
  let .step _ s h := first impossible (by decide) | return false
  let .blocked id := observe (scan := impossible) (by decide) s h | return false
  return id.bundle.val == 1 && id.index == 0

-- After the split and first placement the selector must revisit the same
-- bundle and skip its assigned prefix.
private def incompatible : LiveRangeScan target :=
  ⟨[range [fixed param 2, fixed input 1]], []⟩
#guard Id.run do
  let .step r s h := first incompatible (by decide) | return false
  let .split cut := r.action | return false
  let .step left t ht := observe (scan := incompatible) (by decide) s h | return false
  let .step right u _ := observe (scan := incompatible) (by decide) t ht | return false
  return cut == ⟨1, some 2⟩ && atReg left 2 && right.selected.index == 1 && atReg right 1 &&
    decide u.Complete

-- All four registers are fixed at entry. With no free register, the
-- reference strategy uses distinct fresh slots for the next two values.
private def pressure : LiveRangeScan target :=
  let arg := fun i => { param with anchor := .result ⟨i⟩ }
  ⟨[range [fixed (arg 0) 0], range [fixed (arg 1) 1], range [fixed (arg 2) 2],
    range [fixed (arg 3) 3], range [arg 4], range [arg 5]], []⟩

private theorem pressure_wf : WellFormed machine pressure := by decide

#guard Id.run do
  let .step _ s₀ h₀ := first pressure pressure_wf | return false
  let .step _ s₁ h₁ := observe pressure_wf s₀ h₀ | return false
  let .step _ s₂ h₂ := observe pressure_wf s₁ h₁ | return false
  let .step _ s₃ h₃ := observe pressure_wf s₂ h₂ | return false
  let .step a s₄ h₄ := observe pressure_wf s₃ h₃ | return false
  let .step b s₅ h₅ := observe pressure_wf s₄ h₄ | return false
  let .complete := observe pressure_wf s₅ h₅ | return false
  let .place (.spill x) := a.action | return false
  let .place (.spill y) := b.action | return false
  return x == ⟨8, 0⟩ && y == ⟨8, 1⟩ && decide (s₅.Valid machine)

end CloverJIT.Allocation.Examples
