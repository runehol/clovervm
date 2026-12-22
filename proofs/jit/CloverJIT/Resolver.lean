import CloverJIT.ResolverStep

namespace CloverJIT

variable {cls : RegisterClass}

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
