import CloverJIT.InferenceProofs
import CloverJIT.TransferExamples

namespace CloverJIT.InferenceProofExamples

open TransferExamples

private def x1 : RegisterAccess target .gpr64 := .program ⟨1⟩
private def x2 : RegisterAccess target .gpr64 := .program ⟨2⟩
private def x3 : RegisterAccess target .gpr64 := .program ⟨3⟩

-- Dropping an overwritten move removes the demand on x2.
private def both := ofCopies scratch [.mov x1 x2, .mov x1 x3]
private def lastMove := ofCopies scratch [.mov x1 x3]

example : Refines both lastMove := by
  apply refines_iff_requirements.mpr
  constructor
  · funext dst
    unfold effect
    generalize target.embed dst = loc
    by_cases h : Storage.reg .gpr (1 : Nat) = loc
    · subst loc
      rfl
    · simp [both, lastMove, ofCopies, ofCopy, origin, lookup, x1, RegisterAccess.storage,
        target, AllocationType.registerClass, embed, h]
  · refine ⟨_, _, rfl, rfl, ?_⟩
    change Extends (T := target)
      (fun loc => if loc = .reg .gpr 3 then some .gpr64
        else if loc = .reg .gpr 2 then some .gpr64 else none)
      (fun loc => if loc = .reg .gpr 3 then some .gpr64 else none)
    intro loc ty
    by_cases h : loc = .reg .gpr 3 <;> simp [h]

example : ¬ Refines lastMove both := by
  intro h
  have used : Mentions both (.reg .gpr 2) := by
    apply (mentions_iff_typed (t := both) rfl _).mpr
    rfl
  have bad := (mentions_iff_typed (t := lastMove) rfl _).mp (h.locations _ used)
  exact Bool.false_ne_true bad

-- A load into scratch leaves all program origins unchanged.
private def extraLoad := ofCopies scratch [.loadStack (ty := .gpr64) .saved ⟨80⟩]

example : effect extraLoad = effect [] := by
  funext dst
  have ne : scratch.saved .gpr64 ≠ target.embed dst := by
    cases dst <;> simp [scratch, target, embed, AllocationType.registerClass] <;> omega
  simp [effect, origin, extraLoad, ofCopies, ofCopy, lookup, RegisterAccess.storage, ne]

example : ¬ Refines [] extraLoad := by
  intro h
  have used : Mentions extraLoad (.stack 80 8) := by
    apply (mentions_iff_typed (t := extraLoad) rfl _).mpr
    rfl
  have bad := h.locations _ used
  simp [Mentions, MentionsStorage] at bad

-- Scratch destinations are allowed when no new read is required.
private def save := ofCopies scratch [.mov .saved x3]

example : Refines lastMove (lastMove ++ save) := by
  refine ⟨?_, ⟨fun _ => some AllocationType.gpr64, ?_⟩, ?_⟩
  · funext dst
    have ne : scratch.saved .gpr64 ≠ target.embed dst := by
      cases dst <;> simp [scratch, target, embed, AllocationType.registerClass] <;> omega
    have untouched : origin save (target.embed dst) = target.embed dst := by
      simp [origin, save, ofCopies, ofCopy, lookup, RegisterAccess.storage, ne]
    unfold effect
    rw [origin_append, untouched]
  · simp [lastMove, ofCopies, ofCopy, TraceReads, PhaseReads]
  · intro σ reads
    refine (TraceReads.append_iff ..).mpr ⟨reads, ?_⟩
    simp [lastMove, ofCopies, ofCopy, TraceReads, PhaseReads] at reads
    simp [save, ofCopies, ofCopy, TraceReads, PhaseReads]
    exact reads

-- Identity effects can still require and mention their inputs.
private def selfCopy := ofCopies scratch [.mov x1 x1]
private def swap : ParallelTransfer target :=
  ⟨[⟨.gpr64, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

example : Mentions selfCopy (.reg .gpr 1) := by
  apply (mentions_iff_origin_typed (t := selfCopy) rfl _).mpr
  rfl

example : Mentions (ofSchedule [swap, swap]) (.reg .gpr 2) := by
  apply (mentions_iff_typed (t := ofSchedule [swap, swap]) rfl _).mpr
  rfl

end CloverJIT.InferenceProofExamples
