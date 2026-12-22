import CloverJIT.ResolverStep

namespace CloverJIT

variable {T : Target}

def resolvePending (ps : List (PendingAssignment T)) : Copies T :=
  if h : ps = [] then []
  else
    let r := step ps h
    r.copies ++ resolvePending r.remaining
termination_by ps.length
decreasing_by
  rw [step_length]
  exact Nat.sub_lt (List.length_pos_iff.mpr h) Nat.zero_lt_one

def resolve (transfer : NormalizedTransfer T) : Copies T :=
  resolvePending (initializePending transfer)

def lowerSequence (phases : Sequence T) : Copies T :=
  resolve (compose phases)

end CloverJIT
