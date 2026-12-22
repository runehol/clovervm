import CloverJIT.Cycle

namespace CloverJIT

variable {cls : RegisterClass}

def step (ps : List (PendingAssignment cls)) (h : ps ≠ []) : StepResult cls :=
  let i := select ps h
  let a := ps.get i
  let copies := if a.ready then a.emit else saveDestination a.dst :: a.emit
  let survivors := redirect (ps.eraseIdx i.val) a.substitution
  ⟨copies, updateReady survivors a.src⟩

theorem step_length (ps : List (PendingAssignment cls)) (h : ps ≠ []) :
    (step ps h).remaining.length = ps.length - 1 := by
  have update_length (xs : List (PendingAssignment cls)) (src : AnyLocation cls) :
      (updateReady xs src).length = xs.length := by
    unfold updateReady
    split <;> simp
  have redirect_length (xs : List (PendingAssignment cls)) (sub : Option (Substitution cls)) :
      (redirect xs sub).length = xs.length := by
    cases sub <;> simp [redirect]
  simp only [step, update_length, redirect_length, List.length_eraseIdx_of_lt (select ps h).isLt]

def resolvePending (ps : List (PendingAssignment cls)) : List (InsertedCopy cls) :=
  if h : ps = [] then []
  else
    let r := step ps h
    r.copies ++ resolvePending r.remaining
termination_by ps.length
decreasing_by
  rw [step_length]
  exact Nat.sub_lt (List.length_pos_iff.mpr h) Nat.zero_lt_one

def resolve (transfer : NormalizedTransfer cls) : List (InsertedCopy cls) :=
  resolvePending (initializePending transfer)

def lowerSequence (phases : TransferSequence cls) : List (InsertedCopy cls) :=
  resolve (compose phases)

end CloverJIT
