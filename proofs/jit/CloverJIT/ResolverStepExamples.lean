import CloverJIT.ResolverProofs
import CloverJIT.CompositionProofs
import CloverJIT.TransferExamples
import CloverJIT.Verification

namespace CloverJIT.ResolverStepExamples

open TransferExamples

-- Select the first ready load in the middle of the list. Reusing it
-- releases the slot writer without moving that writer behind the other reader.
private def shared : ParallelTransfer target :=
  ⟨[⟨.simd64, .stack ⟨0⟩, .reg ⟨3⟩⟩,
    ⟨.gpr64Raw, .reg ⟨1⟩, .stack ⟨0⟩⟩,
    ⟨.gpr64Raw, .reg ⟨2⟩, .stack ⟨0⟩⟩], by decide⟩

private def ps := initializePending (compose [shared])
private theorem nonempty : ps ≠ [] := by intro h; cases h
private def result := step ps nonempty

example : result.copies = [.loadStack (ty := .gpr64Raw) (.program ⟨1⟩) ⟨0⟩] := rfl
example : result.remaining =
    [⟨.simd64, .stack ⟨0⟩, .program (.reg ⟨3⟩), true⟩,
     ⟨.gpr64Raw, .reg ⟨2⟩, .program (.reg ⟨1⟩), true⟩] := rfl

example : verifyRefinement [ofPending scratch ps (by decide)]
    (ofCopies scratch result.copies ++ [ofPending scratch result.remaining
      (step_unique nonempty (by decide))]) = true := rfl

private theorem valid : ValidPending scratch ps :=
  initializePending_valid scratch _
    (compose_refines [shared] ((inferTypes_isSome_iff _).mp rfl)).consistent

example : Refines [ofPending scratch ps valid.unique]
    (ofCopies scratch result.copies ++ [ofPending scratch result.remaining
      (step_unique nonempty valid.unique)]) :=
  step_refines scratch_safe interferes_refl nonempty valid

-- The emitted load and the redirected register reader both see the incoming slot.
example : origin (ofCopies scratch result.copies) (.program (.reg .gpr 1)) =
    .program (.stack 0 8) :=
  Resolver.step_program_origin nonempty valid (.reg .gpr 1)

example : result.remaining.map (fun c =>
    (c.ty, c.dst.storage, origin (ofCopies scratch result.copies) (c.src.storage scratch))) =
    [(.simd64, .stack 0 8, .program (.reg .simd 3)),
     (.gpr64Raw, .reg .gpr 2, .program (.stack 0 8))] :=
  Resolver.step_survivor_origins scratch_safe interferes_refl nonempty valid

-- An ordinary move from a live save leaves a separate program reader alone.
private def fromSave : PendingAssignment target := ⟨.gpr32Raw, .reg ⟨2⟩, .saved, true⟩

example : origin (ofCopies scratch fromSave.emit) (.program (.reg .gpr 2)) =
    .scratch (scratch.saved .gpr32Raw) :=
  Resolver.emit_origin scratch fromSave _ (by simp)

example : origin (ofCopies scratch fromSave.emit) (.program (.reg .gpr 3)) =
    .program (.reg .gpr 3) :=
  Resolver.emit_origin scratch fromSave _ (by simp)

-- A pending save remains a scratch read even when its ready flag is false.
private def saved : PendingAssignment target := ⟨.gpr32Raw, .reg ⟨2⟩, .saved, false⟩

example : (ofPending scratch [saved] (by decide)).assignments =
    [⟨.gpr32Raw, .program (.reg .gpr 2), .scratch (scratch.saved .gpr32Raw)⟩] := rfl

-- Deliberately inconsistent flag. Only malformed inputs can take this fallback.
example : step [saved] (by simp) = emitReady saved [] := rfl

end CloverJIT.ResolverStepExamples
