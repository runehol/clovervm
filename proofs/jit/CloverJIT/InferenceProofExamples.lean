import CloverJIT.InferenceProofs
import CloverJIT.TransferExamples

namespace CloverJIT.InferenceProofExamples

open AArch64 TransferExamples

private def x1 : RegisterAccess target .gpr64Raw := .program ⟨1⟩
private def x2 : RegisterAccess target .gpr64Raw := .program ⟨2⟩
private def x3 : RegisterAccess target .gpr64Raw := .program ⟨3⟩

-- Dropping an overwritten move removes the demand on x2.
private def both := ofCopies scratch [.mov x1 x2, .mov x1 x3]
private def lastMove := ofCopies scratch [.mov x1 x3]

example : Refines both lastMove := by
  apply refines_iff_requirements.mpr
  constructor
  · funext dst
    unfold effect
    generalize AnyStorage.program (T := target) dst = loc
    by_cases h : AnyStorage.program (T := target) (.reg .gpr 1) = loc
    · subst loc
      rfl
    · simp [both, lastMove, ofCopies, ofCopy, origin, lookup, x1, RegisterAccess.storage]
      simp +instances [AllocationType.registerClass, h] <;> rfl
  · refine ⟨_, _, rfl, rfl, ?_⟩
    change Extends (T := target)
      (fun loc => if loc = .program (.reg .gpr 3) then some .gpr64Raw
        else if loc = .program (.reg .gpr 2) then some .gpr64Raw else none)
      (fun loc => if loc = .program (.reg .gpr 3) then some .gpr64Raw else none)
    intro loc ty
    by_cases h : loc = .program (.reg .gpr 3) <;> simp [h]

example : ¬ Refines lastMove both := by
  intro h
  have used : Mentions both (.reg .gpr 2) := by
    apply (mentions_iff_typed (t := both) rfl _).mpr
    rfl
  have bad := (mentions_iff_typed (t := lastMove) rfl _).mp (h.locations _ used)
  exact Bool.false_ne_true bad

-- A load into scratch leaves all program origins unchanged.
private def extraLoad := ofCopies scratch [.loadStack (ty := .gpr64Raw) .saved ⟨80⟩]

example : effect extraLoad = effect [] := by
  funext dst
  simp [effect, origin, extraLoad, ofCopies, ofCopy, lookup, RegisterAccess.storage]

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
  refine ⟨?_, ⟨fun _ => some AllocationType.gpr64Raw, ?_⟩, ?_⟩
  · funext dst
    have untouched : origin save (.program dst) = .program dst := by
      simp [origin, save, ofCopies, ofCopy, lookup, RegisterAccess.storage]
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
  ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

example : Mentions selfCopy (.reg .gpr 1) := by
  apply (mentions_iff_origin_typed (t := selfCopy) rfl _).mpr
  rfl

example : Mentions (ofSchedule [swap, swap]) (.reg .gpr 2) := by
  apply (mentions_iff_typed (t := ofSchedule [swap, swap]) rfl _).mpr
  rfl

end CloverJIT.InferenceProofExamples
