import CloverJIT.SequenceProofs
import CloverJIT.TransferExamples
import CloverJIT.Verification

namespace CloverJIT.SequenceExamples

open TransferExamples

-- A dead load changes no observable origin, yet introduces a new program read.
private def deadLoad : Copies target := [.loadStack (ty := .gpr64Raw) .saved ⟨9999⟩]

example : scheduledEffect [] = copyEffect scratch deadLoad := by
  funext dst
  simp [scheduledEffect, ofSchedule, copyEffect, effect, deadLoad, ofCopies,
    ofCopy, origin, lookup, RegisterAccess.storage]

example : ¬ Refines (ofSchedule []) (ofCopies scratch deadLoad) := by
  intro h
  have used : Mentions (ofCopies scratch deadLoad) (.stack 9999 8) := by
    apply (mentions_iff_typed (t := ofCopies scratch deadLoad) rfl _).mpr
    rfl
  have introduced := h.locations _ used
  simp [Mentions, MentionsStorage, ofSchedule] at introduced

private def joint (parts : List (Sequence target)) :=
  ofCopies scratch (lowerSequence parts.flatten)

private def separate (parts : List (Sequence target)) :=
  ofCopies scratch (parts.flatMap lowerSequence)

-- Lowering the first write separately keeps the demand on x2.
private def overwritten : List (Sequence target) :=
  [[⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩], by decide⟩],
   [⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨3⟩⟩], by decide⟩]]

private def demands (t : Trace target) :=
  (inferTypes t).map fun r => (r (.program (.reg .gpr 2)), r (.program (.reg .gpr 3)))

example : demands (separate overwritten) = some (some .gpr64Raw, some .gpr64Raw) := by decide +kernel
example : demands (joint overwritten) = some (none, some .gpr64Raw) := by decide +kernel

example : Refines (separate overwritten) (joint overwritten) :=
  joint_refines_parts scratch_safe interferes_refl overwritten ((inferTypes_isSome_iff _).mp rfl)

example : ¬ Refines (joint overwritten) (separate overwritten) := by
  rw [← verifyRefinement_correct]
  decide +kernel

-- The exit swap and arm swap cancel only when lowered together.
private def swap : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

private def cancelled := [[swap], [swap]]

example : (separate cancelled).length = 6 := by decide +kernel
example : (joint cancelled).length = 0 := by decide +kernel

private def gpr : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .stack ⟨0⟩, .reg ⟨1⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .stack ⟨8⟩⟩], by decide⟩

private def simd : ParallelTransfer target :=
  ⟨[⟨.simd64, .reg ⟨0⟩, .stack ⟨0⟩⟩, ⟨.simd64, .stack ⟨8⟩, .reg ⟨3⟩⟩], by decide⟩

-- Neither class order can serialize this single parallel phase.
private def crossing : ParallelTransfer target :=
  ⟨gpr.assignments ++ simd.assignments, by decide⟩

example : verifyRefinement (ofSchedule [crossing]) (separate [[gpr], [simd]]) = false := by
  decide +kernel

example : verifyRefinement (ofSchedule [crossing]) (separate [[simd], [gpr]]) = false := by
  decide +kernel

-- Splitting after the complete phase lets the next phase read the new values.
private def opposing : List (Sequence target) :=
  [[crossing],
   [⟨[⟨.gpr64Raw, .reg ⟨4⟩, .stack ⟨0⟩⟩, ⟨.simd64, .reg ⟨5⟩, .stack ⟨8⟩⟩], by decide⟩]]

private theorem valid : TypeConsistent opposing.flatten := (inferTypes_isSome_iff _).mp rfl

example : Refines (ofSchedule opposing.flatten) (separate opposing) :=
  lowerParts_refines scratch_safe interferes_refl opposing valid

example : Refines (ofSchedule opposing.flatten) (joint opposing) :=
  lowerSequence_refines scratch_safe interferes_refl _ valid

example : verifyRefinement (ofSchedule opposing.flatten) (separate opposing) = true := by
  decide +kernel

example : verifyRefinement (ofSchedule opposing.flatten) (joint opposing) = true := by
  decide +kernel

example : countWrites scratch (lowerSequence opposing.flatten) (.stack 0 8) = 1 := by
  rw [lowerSequence_writes scratch valid]
  rfl

end CloverJIT.SequenceExamples
