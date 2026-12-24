import CloverJIT.Allocation.Termination

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T} {w : Weight T}
  {scratch : Scratch T}

inductive Outcome (bundleCount : Nat) where
  | complete
  | blocked (selected : SliceId bundleCount)
  deriving DecidableEq

structure Result (bs : Array (Bundle T)) where
  assignment : Assignment bs
  outcome : Outcome bs.size
  trace : List (StepRecord bs)

/-- Records use the slice indices current at each step. Replay needs the
    same bundles, target and weight, but no selector or placement policy. -/
def replay (a : AllocationTarget T) (w : Weight T) (trace : List (StepRecord bs)) :=
  trace.foldlM (fun s r => r.replay s a w) (Assignment.initial bs)

structure Result.Correct (a : AllocationTarget T) (w : Weight T) (r : Result bs) : Prop where
  valid : r.assignment.Valid a
  replayed : replay a w r.trace = some r.assignment
  justified : match r.outcome with
    | .complete => r.assignment.Complete
    | .blocked sl => r.assignment.Unassigned sl ∧
        ¬ Nonempty (PermittedStep a w r.assignment sl)

theorem PermittedStep.extend_replay {s : Assignment bs} {sl : SliceId bs.size} {rev : List (StepRecord bs)}
    (history : replay a w rev.reverse = some s) (step : PermittedStep a w s sl) :
    replay a w (step.record :: rev).reverse = some step.successor := by
  unfold replay at *
  rw [List.reverse_cons, List.foldlM_append, history]
  simp [step.replay_record]

namespace Strategy

/-- The reverse accumulator holds only actions. Validity and replay
    travel as erased proofs, so neither replay nor the measure runs here. -/
private def loop (strategy : Strategy a w bs) (laws : TargetLaws a scratch)
    (s : Assignment bs) (valid : s.Valid a) (rev : List (StepRecord bs))
    (history : replay a w rev.reverse = some s) : {r : Result bs // r.Correct a w} :=
  if h : s.Unfinished then
    let selected := strategy.select s valid h
    match strategy.choose s valid selected.val selected.property with
    | .blocked proof =>
      ⟨⟨s, .blocked selected.val, rev.reverse⟩, valid, history, selected.property, proof⟩
    | .step step =>
      loop strategy laws step.successor (step.preserves_valid laws valid)
        (step.record :: rev) (step.extend_replay history)
  else
    ⟨⟨s, .complete, rev.reverse⟩, valid, history, h⟩
termination_by s.measure w
decreasing_by exact step.decreases valid

def run (strategy : Strategy a w bs) (laws : TargetLaws a scratch) : Result bs :=
  (strategy.loop laws (Assignment.initial bs) strategy.initial_valid [] rfl).val

theorem run_correct (strategy : Strategy a w bs) (laws : TargetLaws a scratch) :
    (strategy.run laws).Correct a w :=
  (strategy.loop laws (Assignment.initial bs) strategy.initial_valid [] rfl).property

end Strategy
end CloverJIT.Allocation
