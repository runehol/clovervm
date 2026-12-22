import CloverJIT.JointVerification
import CloverJIT.SequenceProofs

namespace CloverJIT

variable {T : Target} {s : Sequence T} {input : SparseState T}

def Correct (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  Refines (ofSchedule s) (ofCopies scratch cs)

def Optimal (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  ∀ t : Trace T, Refines (ofSchedule s) t → Refines t (ofCopies scratch cs)

theorem correct_optimal_iff (scratch : Scratch T) (s : Sequence T) (cs : Copies T)
    (h : TypeConsistent s) :
    Correct scratch s cs ∧ Optimal scratch s cs ↔
      Refines (ofSchedule [(compose s).val]) (ofCopies scratch cs) :=
  ⟨fun hc => hc.2 _ (compose_refines s h),
   fun hr => ⟨(compose_refines s h).trans hr, fun _ ht => (compose_optimal ht).trans hr⟩⟩

namespace JointVerification

theorem summary_eq (hs : SparseState.summarize (ofSchedule s) = some input) :
    summarize (ofSchedule s) = some input.toSymbolic := by
  rw [← SparseState.summarize_correct, hs]
  rfl

theorem lookup_eq (hs : SparseState.summarize (ofSchedule s) = some input)
    (loc : AnyStorage T) : input.origins.lookup loc = origin (ofSchedule s) loc := by
  change input.toSymbolic.origins loc = _
  rw [summarize_origins (summary_eq hs), execute_eq_origin]
  rfl

private theorem scratch_unchanged (s : Sequence T) (r : T.ScratchStorage) :
    origin (ofSchedule s) (.scratch r) = .scratch r := by
  induction s with
  | nil => rfl
  | cons p s ih =>
    change lookup (ofPhase p) (origin (ofSchedule s) (.scratch r)) = _
    rw [ih]
    have miss : (ofPhase p).assignments.find? (fun a => decide (a.dst = .scratch r)) = none := by
      simp [List.find?_eq_none, ofPhase]
    simp [lookup, miss]

theorem no_scratch_entry (hs : SparseState.summarize (ofSchedule s) = some input)
    (r : T.ScratchStorage) (loc : AnyStorage T) : (.scratch r, loc) ∉ input.origins.entries := by
  rw [Origins.mem_iff, lookup_eq hs, scratch_unchanged]
  simp

theorem entry_iff (hs : SparseState.summarize (ofSchedule s) = some input)
    (d : T.ProgramStorage) (loc : AnyStorage T) :
    (.program d, loc) ∈ input.origins.entries ↔
      effect (ofSchedule s) d ≠ .program d ∧ effect (ofSchedule s) d = loc := by
  rw [Origins.mem_iff, lookup_eq hs]
  unfold effect
  constructor
  · rintro ⟨eq, ne⟩
    exact ⟨fun bad => ne (bad.symm.trans eq), eq⟩
  · rintro ⟨ne, eq⟩
    exact ⟨eq, fun bad => ne (eq.trans bad.symm)⟩

private theorem needed_iff (hs : SparseState.summarize (ofSchedule s) = some input)
    (loc : AnyStorage T) :
    input.origins.entries.any (fun e => e.2 == loc) = true ↔ NeededOrigin input.toSymbolic loc := by
  rw [List.any_eq_true, neededOrigin_iff (summary_eq hs) loc]
  constructor
  · rintro ⟨⟨dst, src⟩, mem, eq⟩
    have same : src = loc := eq_of_beq eq
    subst src
    cases dst with
    | scratch r => exact (no_scratch_entry hs r loc mem).elim
    | program p => exact ⟨p, (entry_iff hs p loc).mp mem⟩
  · rintro ⟨p, hp⟩
    exact ⟨(.program p, loc), (entry_iff hs p loc).mpr hp, by simp⟩

/-- Searching the sparse sources retains exactly the demands of the normalized phase. -/
theorem requiredInputs_minimum (hs : SparseState.summarize (ofSchedule s) = some input) :
    inferTypes (ofSchedule [(compose s).val]) = some (requiredInputs input) := by
  rw [compose_requirements (summary_eq hs)]
  congr 1
  funext loc
  by_cases h : NeededOrigin input.toSymbolic loc
  · simp only [optimalRequirements, requiredInputs, ite_eq_left h, ite_eq_left ((needed_iff hs loc).mpr h)]
    rfl
  · simp only [optimalRequirements, requiredInputs, ite_eq_right h, ite_eq_right (mt (needed_iff hs loc).mp h)]

theorem correct_optimal_iff_reads (hs : SparseState.summarize (ofSchedule s) = some input)
    (scratch : Scratch T) (cs : Copies T) :
    Correct scratch s cs ∧ Optimal scratch s cs ↔
      effect (ofSchedule s) = effect (ofCopies scratch cs) ∧
      TraceReads (requiredInputs input) (ofCopies scratch cs) := by
  have inf : inferTypes (ofSchedule s) = some input.requirements := by
    rw [inferTypes, summary_eq hs]
    rfl
  have valid : TypeConsistent s := ⟨_, (inferTypes_minimum inf).1⟩
  rw [correct_optimal_iff scratch s cs valid, refines_iff_minimum (requiredInputs_minimum hs),
    ← (compose_refines s valid).1]

end JointVerification
end CloverJIT
