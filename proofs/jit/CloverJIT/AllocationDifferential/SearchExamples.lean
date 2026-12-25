import CloverJIT.AllocationDifferential.Search
import CloverJIT.AllocationDifferential.Target

namespace CloverJIT.AllocationDifferential.Examples

open Allocation MaterializerDifferential

private def cfg : Config where
  registers := fun _ => ⟨[0, 1], 16, 17⟩
  fixedCells := []

private def weight : Weight target := fun _ _ => 0

private def runSearch (scan : LiveRangeScan target) (wf : WellFormed (machine cfg) scan)
    (limit : Nat) (score : Score (machine cfg) (pack scan []) := fun _ _ _ => 0) :=
  search (targetLaws (cfg := cfg) (by decide)) (pack_correct _ _ wf []).valid weight score limit

private def fixedAt (id : Nat) (reg : Fin 64) : LiveRange target :=
  ⟨.gpr64Raw, [⟨1, .defn, .result ⟨id⟩, .fixedLocation (.reg reg), false⟩]⟩

private def pair : LiveRangeScan target := ⟨[fixedAt 0 0, fixedAt 1 1], []⟩

-- The final visit is a duplicate, even when the fourth state fills the budget.
#guard Id.run do
  let r := runSearch pair (by decide) 4
  let some best := r.best | return false
  let some replayed := replay (machine cfg) weight best.trace | return false
  return !r.limitReached && r.visited == 4 && r.completed == 1 && r.duplicates == 1 &&
    r.deadEnds == 0 && best.trace.map (·.selected.bundle.val) == [0, 1] &&
    assignmentKey replayed == assignmentKey best.assignment

-- The first branch completes before the second branch reaches the limit.
#guard Id.run do
  let r := runSearch pair (by decide) 3
  return r.limitReached && r.visited == 3 && r.completed == 1 && r.best.isSome &&
    r.duplicates == 0

#guard Id.run do
  let r := runSearch pair (by decide) 0
  return r.limitReached && r.visited == 0 && r.best.isNone

#guard Id.run do
  let r := runSearch ⟨[], []⟩ (by decide) 1
  return !r.limitReached && r.visited == 1 && r.completed == 1 &&
    r.best.any (fun best => best.trace.isEmpty)

-- Either fixed definition can go first. Each leaves the other blocked.
private def impossible : LiveRangeScan target := ⟨[fixedAt 0 0, fixedAt 1 0], []⟩
#guard Id.run do
  let r := runSearch impossible (by decide) 3
  return !r.limitReached && r.visited == 3 && r.deadEnds == 2 && r.completed == 0 && r.best.isNone

-- Incompatible fixed requirements force a split at 2 before either placement.
private def forced : LiveRangeScan target :=
  ⟨[⟨.gpr64Raw, [⟨1, .defn, .result ⟨0⟩, .fixedLocation (.reg 0), false⟩,
             ⟨2, .use, .operand ⟨1⟩ 0, .fixedLocation (.reg 1), true⟩]⟩], []⟩
#guard Id.run do
  let r := runSearch forced (by decide) 5
  let some best := r.best | return false
  let [first, _, _] := best.trace | return false
  let .split c := first.action | return false
  return c == ⟨1, some 2⟩ && !r.limitReached && r.visited == 5 && r.completed == 1

private def choice : LiveRangeScan target :=
  ⟨[⟨.gpr64Raw, [⟨1, .defn, .result ⟨0⟩, .anyLocation, false⟩]⟩], []⟩

-- Keep the first trace on equal scores.
#guard Id.run do
  let r := runSearch choice (by decide) 4
  let some best := r.best | return false
  let [step] := best.trace | return false
  let .place (.physical (.reg reg)) := step.action | return false
  return reg == 0

-- Registers are tried before the spill. Prefer the spill for this test only.
#guard Id.run do
  let r := runSearch choice (by decide) 4 fun s _ _ => if s.usedSlots.isEmpty then 1 else 0
  let some best := r.best | return false
  return !r.limitReached && r.completed == 3 && best.score == 0 &&
    best.assignment.usedSlots == [⟨8, 0⟩]

end CloverJIT.AllocationDifferential.Examples
