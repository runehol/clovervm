import CloverJIT.Refinement
import CloverJIT.TransferExamples

namespace CloverJIT.RefinementExamples

open TransferExamples

private def wide := ofCopies scratch [.mov (ty := .gpr64) (.program ⟨1⟩) (.program ⟨2⟩)]
private def narrow := ofCopies scratch [.mov (ty := .gpr32) (.program ⟨1⟩) (.program ⟨2⟩)]

-- Each copy is legal on its own and both have the same storage effect.
example : effect wide = effect narrow := by
  funext dst
  unfold effect
  generalize target.embed dst = loc
  by_cases h : Storage.reg .gpr (1 : Nat) = loc <;>
    simp [origin, wide, narrow, ofCopies, ofCopy, lookup, RegisterAccess.storage,
      target, embed, AllocationType.registerClass, h]

private theorem wideReads : TraceReads (T := target) (fun _ => some .gpr64) wide := by
  simp [wide, ofCopies, ofCopy, TraceReads, PhaseReads]

example : TypeConsistentTrace wide := ⟨_, wideReads⟩
example : TypeConsistentTrace narrow := by
  refine ⟨fun _ => some .gpr32, ?_⟩
  simp [narrow, ofCopies, ofCopy, TraceReads, PhaseReads]

example : ¬ Refines wide narrow := by
  intro h
  have reads := h.2.2 _ wideReads
  simp [narrow, ofCopies, ofCopy, TraceReads, PhaseReads] at reads

-- A narrow write followed by a wide read of the same register is impossible.
private def invalid := narrow ++ ofCopies scratch
  [.mov (ty := .gpr64) (.program ⟨3⟩) (.program ⟨1⟩)]

example : ¬ Refines invalid invalid := by
  intro h
  obtain ⟨σ, reads⟩ := h.2.1
  simp [invalid, narrow, ofCopies, ofCopy, TraceReads, PhaseReads, executePhase] at reads
  exact (by decide : (some AllocationType.gpr32) ≠ some .gpr64) (reads.1.symm.trans reads.2)

private def save := ofCopies scratch [.mov (ty := .gpr64) .saved (.program ⟨2⟩)]
private def restore := ofCopies scratch [.mov (ty := .gpr64) (.program ⟨1⟩) .saved]

private def onlyX2 : Typing target
  | .reg .gpr 2 => some .gpr64
  | _ => none

-- The save makes the suffix readable even with untyped scratch at entry.
private theorem savedReads : TraceReads onlyX2 (save ++ restore) := by
  simp [save, restore, ofCopies, ofCopy, TraceReads, PhaseReads, executePhase]
  rfl

-- Overwriting the restore hides the scratch read from the final effect.
example : effect wide = effect (restore ++ wide) := by
  funext dst
  unfold effect
  generalize target.embed dst = loc
  rw [origin_append]
  by_cases h : Storage.reg .gpr (1 : Nat) = loc <;>
    simp [origin, wide, restore, ofCopies, ofCopy, lookup, RegisterAccess.storage,
      target, embed, AllocationType.registerClass, h]
  subst loc
  rfl

example : ¬ Refines wide (restore ++ wide) := by
  intro h
  have reads : TraceReads onlyX2 wide := by
    simp [wide, ofCopies, ofCopy, TraceReads, PhaseReads]
    rfl
  have bad := ((TraceReads.append_iff ..).mp (h.2.2 _ reads)).1
  simp [restore, ofCopies, ofCopy, TraceReads, PhaseReads] at bad
  exact (by decide : (none : Option AllocationType) ≠ some .gpr64) bad

-- The SIMD load must see the old stack occupant before the GPR store.
private def mixed : Sequence target :=
  [⟨[⟨.gpr64, .stack ⟨0⟩, .reg ⟨2⟩⟩, ⟨.simd64, .reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩]

private def lowered := ofCopies scratch
  [.loadStack (ty := .simd64) (.program ⟨1⟩) ⟨0⟩,
   .storeStack (ty := .gpr64) ⟨0⟩ (.program ⟨2⟩)]

private theorem mixedRefines : Refines (ofSchedule mixed) lowered := by
  refine ⟨?_, ?_, ?_⟩
  · funext dst
    unfold effect
    generalize target.embed dst = loc
    by_cases h : Storage.stack (Index := Nat) 0 8 = loc <;>
      simp [mixed, lowered, origin, ofSchedule, ofPhase, ofCopies, ofCopy, lookup,
        ProgramLocation.storage, RegisterAccess.storage, target, AllocationType.registerClass,
        AllocationType.width, List.find?_cons, embed, h]
    rfl
  · refine ⟨fun | .stack .. => some .simd64 | _ => some .gpr64, ?_⟩
    simp [mixed, ofSchedule, ofPhase, TraceReads, PhaseReads]
    exact ⟨rfl, rfl⟩
  · intro σ reads
    simp [mixed, ofSchedule, ofPhase, TraceReads, PhaseReads] at reads
    simp [lowered, ofCopies, ofCopy, TraceReads, PhaseReads, executePhase]
    exact ⟨reads.2, reads.1⟩

example : ScratchIndependent lowered :=
  mixedRefines.scratchIndependent (TypeConsistent.scratchIndependent mixedRefines.2.1)

-- Removing a save preserves program state until a later read observes it.
private theorem dropSave : Refines save [] := by
  refine ⟨?_, ⟨onlyX2, ((TraceReads.append_iff ..).mp savedReads).1⟩, fun _ _ => trivial⟩
  funext dst
  have disjoint : scratch.saved .gpr64 ≠ target.embed dst := by
    cases dst <;> simp [scratch, target, embed, AllocationType.registerClass] <;> omega
  simp [effect, origin, save, ofCopies, ofCopy, lookup, RegisterAccess.storage, disjoint]

private theorem cannotDropSave : ¬ Refines (save ++ restore) ([] ++ restore) := by
  intro h
  have bad := h.2.2 _ savedReads
  simp [restore, ofCopies, ofCopy, TraceReads, PhaseReads] at bad
  exact (by decide : (none : Option AllocationType) ≠ some .gpr64) bad

example : ¬ ScratchIndependent restore :=
  fun independent => cannotDropSave (dropSave.append independent ⟨onlyX2, savedReads⟩)

-- A continuation that supplies its own save can follow either prefix.
private theorem selfContained : ScratchIndependent (save ++ restore) := by
  refine ⟨onlyX2, ?_, savedReads⟩
  intro loc outside
  have ne := outside (.reg .gpr 2)
  unfold onlyX2
  split
  · exact (ne rfl).elim
  · rfl

example : Refines (save ++ (save ++ restore)) ([] ++ (save ++ restore)) := by
  apply dropSave.append selfContained
  refine ⟨onlyX2, ?_⟩
  simp [save, restore, ofCopies, ofCopy, TraceReads, PhaseReads, executePhase]
  rfl

end CloverJIT.RefinementExamples
