import CloverJIT.Allocation.Completion
import CloverJIT.Allocation.ReferenceStrategyProofs
import CloverJIT.Allocation.FeasibilityExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def weight : Weight target := fun _ _ => 0

private def allocate (scan : LiveRangeScan target) (wf : WellFormed machine scan) :=
  let strategy := Strategy.reference machineLaws (pack_correct machine scan wf []).valid weight
  strategy.run machineLaws

-- The theorem proves equality of the entire assignment. Also execute replay
-- here and check validity and the reported stopping condition independently.
private def replayOK {bs : Array (Bundle target)} (r : Result bs) :=
  (replay machine weight r.trace).any fun s =>
    decide (s.Valid machine) && match r.outcome with
    | .complete => decide s.Complete
    | .blocked id => decide (s.Unassigned id) && (ReferenceStrategy.probe machine weight s id).isNone

private def atReg {bs : Array (Bundle target)} (record : StepRecord bs) (n : Fin 8) :=
  match record.action with
  | .place (.physical (.reg r)) => r.index == n
  | _ => false

#guard Id.run do
  let r := allocate ⟨[], []⟩ (by decide)
  return r.outcome == .complete && r.trace.isEmpty && replayOK r

private def cell : Occ := { param with requirement := .fixedLocation (.stack ⟨16⟩) }
#guard Id.run do
  let r := allocate ⟨[range [cell]], []⟩ (by decide)
  let [step] := r.trace | return false
  let .place (.physical (.stack x)) := step.action | return false
  return r.outcome == .complete && x.byteOffset == 16 && replayOK r

-- Separate anchors can project to exactly the same fixed stack demand.
private def laterCell : Occ := { cell with position := 3, anchor := result.anchor }
private def duplicateCells : LiveRangeScan target :=
  ⟨[range [cell], range [{ cell with anchor := result.anchor }]], []⟩
example : WellFormed machine duplicateCells := by decide
example : ¬ Feasible machine duplicateCells := by decide
#guard Id.run do
  let r := allocate duplicateCells (by decide)
  let .blocked id := r.outcome | return false
  return id.bundle.val == 1 && r.trace.length == 1 && replayOK r

-- Moving the second definition later makes the fixed demands disjoint.
-- The first slice still covers the second definition, so it is evicted
-- and split before the flexible recovery use.
private def sharedCell : LiveRangeScan target :=
  ⟨[range [cell, recovery], range [laterCell]], []⟩
example : Feasible machine sharedCell := by decide
#guard Id.run do
  let r := allocate sharedCell (by decide)
  let [first, second, retry, _, _] := r.trace | return false
  let .split _ := retry.action | return false
  return first.selected == retry.selected && second.selected.bundle.val == 1 &&
    r.outcome == .complete && replayOK r

-- The fixed register is not the first register in target order.
#guard Id.run do
  let r := allocate ⟨[range [fixed param 3]], []⟩ (by decide)
  let [step] := r.trace | return false
  return r.outcome == .complete && atReg step 3 && replayOK r

-- The temporary cannot evict the fixed clobber in x0. Skip the assigned
-- first bundle and choose the next available register.
private def fallback : LiveRangeScan target := ⟨[range [clobber], range [temp]], []⟩
#guard Id.run do
  let r := allocate fallback (by decide)
  let [first, next] := r.trace | return false
  return r.outcome == .complete && atReg first 0 && next.selected.bundle.val == 1 &&
    atReg next 1 && replayOK r

-- Reverse the order. Now the clobber evicts the already placed temporary.
private def eviction : LiveRangeScan target := ⟨[range [temp], range [clobber]], []⟩
#guard Id.run do
  let r := allocate eviction (by decide)
  let [first, next, retry] := r.trace | return false
  let some t := replay machine weight [first, next] | return false
  return atReg first 0 && atReg next 0 && decide t.Unfinished &&
    t.occupants.map Occupant.coverage == [[⟨3, 4⟩]] &&
    retry.selected == first.selected && atReg retry 1 && r.outcome == .complete && replayOK r

-- Two mandatory definitions on the same register at the same position.
private def impossible : LiveRangeScan target :=
  ⟨[range [clobber], range [fixed result 0]], []⟩
example : ¬ Feasible machine impossible := by decide
#guard Id.run do
  let r := allocate impossible (by decide)
  let .blocked id := r.outcome | return false
  let [placed] := r.trace | return false
  return atReg placed 0 && id.bundle.val == 1 && id.index == 0 && replayOK r

-- After the split and first placement the selector must revisit the same
-- bundle and skip its assigned prefix.
private def incompatible : LiveRangeScan target :=
  ⟨[range [fixed param 2, fixed input 1]], []⟩
#guard Id.run do
  let r := allocate incompatible (by decide)
  let [split, left, right] := r.trace | return false
  let .split cut := split.action | return false
  return cut == ⟨1, some 2⟩ && atReg left 2 && right.selected.index == 1 && atReg right 1 &&
    r.outcome == .complete && replayOK r

-- All four registers are fixed at entry. With no free register, the
-- reference strategy uses distinct fresh slots for the next two values.
private def pressure : LiveRangeScan target :=
  let arg := fun i => { param with anchor := .result ⟨i⟩ }
  ⟨[range [fixed (arg 0) 0], range [fixed (arg 1) 1], range [fixed (arg 2) 2],
    range [fixed (arg 3) 3], range [arg 4], range [arg 5]], []⟩

private theorem pressure_wf : WellFormed machine pressure := by decide

#guard Id.run do
  let r := allocate pressure pressure_wf
  let [_, _, _, _, a, b] := r.trace | return false
  let .place (.spill x) := a.action | return false
  let .place (.spill y) := b.action | return false
  return x == ⟨8, 0⟩ && y == ⟨8, 1⟩ && decide (r.assignment.Valid machine) &&
    r.outcome == .complete && replayOK r

-- Vary only selection. Reversing the current IDs also reverses the order
-- of siblings created during a run, without changing the packed input.
private def lastPending {bs : Array (Bundle target)} (s : Assignment bs) (h : s.Unfinished) :
    {id // s.Unassigned id} :=
  let ids := (List.finRange bs.size).flatMap fun i =>
    (List.range (s.slices i).length).map fun n => SliceId.mk i n
  match eq : ids.reverse.find? (fun id => decide (s.Unassigned id)) with
  | some id =>
    have found := List.find?_some eq
    ⟨id, of_decide_eq_true found⟩
  | none => False.elim (by
      obtain ⟨id, pending⟩ := Assignment.unfinished_iff.mp h
      obtain ⟨x, get, _⟩ := Assignment.unassigned_iff.mp pending
      obtain ⟨lt, _⟩ := List.getElem?_eq_some_iff.mp get
      have mem : id ∈ ids.reverse := List.mem_reverse.mpr (List.mem_flatMap.mpr
        ⟨id.bundle, List.mem_finRange _, List.mem_map.mpr
          ⟨id.index, List.mem_range.mpr lt, rfl⟩⟩)
      exact List.find?_eq_none.mp eq id mem (decide_eq_true pending))

private def reverseOrder (scan : LiveRangeScan target) (wf : WellFormed machine scan) :=
  let strategy := Strategy.reference machineLaws (pack_correct machine scan wf []).valid weight
  { strategy with select := fun s _ h => lastPending s h }

-- The clobber goes first, saving the eviction and retry.
example : Feasible machine eviction := by decide
#guard Id.run do
  let r := (reverseOrder eviction (by decide)).run machineLaws
  let [first, next] := r.trace | return false
  return first.selected.bundle.val == 1 && atReg first 0 && atReg next 1 &&
    r.outcome == .complete && replayOK r

-- The right child now gets its fixed register first.
example : Feasible machine incompatible := by decide
#guard Id.run do
  let r := (reverseOrder incompatible (by decide)).run machineLaws
  let [split, right, left] := r.trace | return false
  let .split _ := split.action | return false
  return right.selected.index == 1 && atReg right 1 && left.selected.index == 0 &&
    atReg left 2 && r.outcome == .complete && replayOK r

-- With contradictory fixed locations the other slice is now blocked.
#guard Id.run do
  let r := (reverseOrder impossible (by decide)).run machineLaws
  let .blocked id := r.outcome | return false
  return id.bundle.val == 0 && id.index == 0 && r.trace.length == 1 && replayOK r

-- Allocate the flexible values first. The later fixed definitions force
-- them back onto the worklist, and both ultimately spill.
example : Feasible machine pressure := by decide
#guard Id.run do
  let r := (reverseOrder pressure pressure_wf).run machineLaws
  return r.trace.length > 6 && r.assignment.usedSlots.length == 2 &&
    r.outcome == .complete && replayOK r

-- Exercise the scan theorem with a successful merge and a later split.
private def merged : LiveRangeScan target :=
  ⟨[range [param, fixed input 0], range [fixed result 1]],
    [.sameAsInput input.anchor result.anchor]⟩
private def requests := merged.connections.map Connection.request
private theorem mergedWF : WellFormed machine merged := by decide
private def mergedStrategy :=
  Strategy.reference machineLaws (pack_correct machine merged mergedWF requests).valid weight

example : (mergedStrategy.run machineLaws).assignment.Complete :=
  (allocation_complete machineLaws mergedWF (by decide) requests mergedStrategy).2.2.1

#guard Id.run do
  let r := mergedStrategy.run machineLaws
  let cuts := r.trace.filterMap fun step => match step.action with
    | .split c => some c
    | .place _ => none
  return (pack merged requests).size == 1 && cuts == [⟨1, some 2⟩, ⟨2, none⟩] &&
    r.outcome == .complete && replayOK r

end CloverJIT.Allocation.Examples
