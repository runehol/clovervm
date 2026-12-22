import CloverJIT.ResolverInvariants
import CloverJIT.TransferExamples
import CloverJIT.Verification

namespace CloverJIT.ResolverStepExamples

open TransferExamples

-- Select the first ready load in the middle of the list. Reusing it
-- releases the slot writer without moving that writer behind the other reader.
private def shared : ParallelTransfer target :=
  ⟨[⟨.simd64, .stack ⟨0⟩, .reg ⟨3⟩⟩,
    ⟨.gpr64, .reg ⟨1⟩, .stack ⟨0⟩⟩,
    ⟨.gpr64, .reg ⟨2⟩, .stack ⟨0⟩⟩], by decide⟩

private def ps := initializePending (compose [shared])
private theorem nonempty : ps ≠ [] := by intro h; cases h
private def result := step ps nonempty

example : result.copies = [.loadStack (ty := .gpr64) (.program ⟨1⟩) ⟨0⟩] := rfl
example : result.remaining =
    [⟨.simd64, .stack ⟨0⟩, .program (.reg ⟨3⟩), true⟩,
     ⟨.gpr64, .reg ⟨2⟩, .program (.reg ⟨1⟩), true⟩] := rfl

example : verifyRefinement [ofPending scratch ps (by decide)]
    (ofCopies scratch result.copies ++ [ofPending scratch result.remaining
      (step_unique nonempty (by decide))]) = true := rfl

-- A pending save remains a scratch read even when its ready flag is false.
private def saved : PendingAssignment target := ⟨.gpr32, .reg ⟨2⟩, .saved, false⟩

example : (ofPending scratch [saved] (by decide)).assignments =
    [⟨.gpr32, .program (.reg .gpr 2), .scratch (scratch.saved .gpr32)⟩] := rfl

-- Deliberately inconsistent flag. Only malformed inputs can take this fallback.
example : step [saved] (by simp) = emitReady saved [] := rfl

end CloverJIT.ResolverStepExamples
