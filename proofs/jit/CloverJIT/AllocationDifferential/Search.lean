import CloverJIT.Allocation.Loop
import CloverJIT.Allocation.Successors
import CloverJIT.AllocationDifferential.AssignmentKey

namespace CloverJIT.AllocationDifferential

open Allocation MaterializerDifferential

variable {bs : Array (Bundle target)} {a : AllocationTarget target}
  {w : Weight target} {scratch : Scratch target}

/-- Scores depend only on the completed assignment, so converging paths
    may share the first trace reaching it. Lower scores win. -/
abbrev Score (a : AllocationTarget target) (bs : Array (Bundle target)) :=
  (s : Assignment bs) → s.Valid a → s.Complete → Nat

structure Solution (a : AllocationTarget target) (w : Weight target)
    (bs : Array (Bundle target)) where
  assignment : Assignment bs
  score : Nat
  trace : List (StepRecord bs)
  valid : assignment.Valid a
  complete : assignment.Complete
  replayed : replay a w trace = some assignment

structure SearchResult (a : AllocationTarget target) (w : Weight target)
    (bs : Array (Bundle target)) where
  best : Option (Solution a w bs) := none
  visited : Nat := 0
  completed : Nat := 0
  duplicates : Nat := 0
  deadEnds : Nat := 0
  limitReached : Bool := false

private structure SearchState (a : AllocationTarget target) (w : Weight target)
    (bs : Array (Bundle target)) where
  seen : Std.HashSet (AssignmentKey bs) := ∅
  result : SearchResult a w bs := {}

/-- The seen set and best result are threaded through siblings. Only
    the reverse trace and current assignment belong to a single path. -/
private def visit (laws : TargetLaws a scratch) (score : Score a bs) (limit : Nat)
    (s : Assignment bs) (valid : s.Valid a) (rev : List (StepRecord bs))
    (history : replay a w rev.reverse = some s) (state : SearchState a w bs) :
    SearchState a w bs := Id.run do
  let key := assignmentKey s
  let r := state.result
  if state.seen.contains key then
    return { state with result := { r with duplicates := r.duplicates + 1 } }
  if state.seen.size >= limit then
    return { state with result := { r with limitReached := true } }
  let seen := state.seen.insert key
  if pending : s.Unfinished then
    let steps := s.successors a w
    if steps.isEmpty then
      return ⟨seen, { r with deadEnds := r.deadEnds + 1 }⟩
    let mut current : SearchState a w bs := ⟨seen, r⟩
    for ⟨_, step⟩ in steps do
      current := visit laws score limit step.successor (step.preserves_valid laws valid)
        (step.record :: rev) (step.extend_replay history) current
      if current.result.limitReached then break
    return current
  else
    let cost := score s valid pending
    let best := if r.best.any (fun old => old.score ≤ cost) then r.best
      else some ⟨s, cost, rev.reverse, valid, pending, history⟩
    return ⟨seen, { r with best, completed := r.completed + 1 }⟩
termination_by s.measure w
decreasing_by exact step.decreases valid

/-- Count distinct assignments, including the initial state. A limit is
    reported only when an unseen assignment would exceed it. -/
def search (laws : TargetLaws a scratch) (wf : ∀ b ∈ bs, WellFormedBundle a b)
    (weight : Weight target) (score : Score a bs) (limit : Nat) : SearchResult a weight bs :=
  let state := visit (w := weight) laws score limit (Assignment.initial bs)
    (Assignment.initial_valid wf) [] rfl {}
  { state.result with visited := state.seen.size }

end CloverJIT.AllocationDifferential
