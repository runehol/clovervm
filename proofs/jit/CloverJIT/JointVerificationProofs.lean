import CloverJIT.JointVerification
import CloverJIT.SequenceProofs

namespace CloverJIT

variable {T : Target} {s : Sequence T} {input : SparseState T}

def Correct (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  Refines (ofSchedule s) (ofCopies scratch cs)

def Optimal (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  ∀ t : Trace T, Refines (ofSchedule s) t → Refines t (ofCopies scratch cs)

def MinimalWrites (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  ∀ d, countWrites scratch cs d =
    if effect (ofSchedule s) d = .program d then 0 else 1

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

variable {scratch : Scratch T} {cs : Copies T}

/-- The counter ignores scratch, but retains repeated writes and cancelled writes. -/
theorem programWriteCount_eq (scratch : Scratch T) (cs : Copies T) :
    programWriteCount (ofCopies scratch cs) = (programWrites scratch cs).length := by
  let increment (n : Nat) (dst : AnyStorage T) :=
    match dst with
    | .program _ => n + 1
    | .scratch _ => n
  have count (ds : List (AnyStorage T)) (n : Nat) :
      ds.foldl increment n = n + (ds.filterMap programDst).length := by
    induction ds generalizing n with
    | nil => simp
    | cons d ds ih =>
      rw [List.foldl_cons, ih]
      cases d <;> simp [List.filterMap_cons, increment, programDst] <;> omega
  unfold programWrites
  rw [← Nat.zero_add ((List.filterMap _ _).length), ← count, List.foldl_flatMap]
  simp only [List.foldl_map]
  rfl

private theorem unwritten (t : Trace T) (d : T.ProgramStorage)
    (miss : AnyStorage.program d ∉ t.flatMap (fun p => p.assignments.map (·.dst))) :
    effect t d = .program d := by
  unfold effect
  induction t with
  | nil => rfl
  | cons p t ih =>
    simp only [List.flatMap_cons, List.mem_append, not_or] at miss
    change lookup p (origin t (.program d)) = _
    rw [ih miss.2]
    have absent : p.assignments.find? (fun a => decide (a.dst = .program d)) = none :=
      List.find?_eq_none.mpr fun a ha eq => miss.1 (List.mem_map.mpr ⟨a, ha, of_decide_eq_true eq⟩)
    simp [lookup, absent]

private theorem unchanged_of_zero {d : T.ProgramStorage} (h : countWrites scratch cs d = 0) :
    effect (ofCopies scratch cs) d = .program d :=
  unwritten _ _ (List.count_eq_zero.mp h)

private theorem no_scratch_key (hs : SparseState.summarize (ofSchedule s) = some input)
    (r : T.ScratchStorage) :
    .scratch r ∉ input.origins.entries.map Prod.fst := by
  simp [List.mem_map, Prod.exists, no_scratch_entry hs]

private theorem mem_keys (hs : SparseState.summarize (ofSchedule s) = some input)
    (d : T.ProgramStorage) :
    .program d ∈ input.origins.entries.map Prod.fst ↔ effect (ofSchedule s) d ≠ .program d := by
  simp [List.mem_map, Prod.exists, entry_iff hs]

private theorem count_program (scratch : Scratch T) (cs : Copies T) (d : T.ProgramStorage) :
    ((programWrites scratch cs).map AnyStorage.program).count (.program d) =
      countWrites scratch cs d := by
  rw [countWrites_eq]
  induction programWrites scratch cs with
  | nil => rfl
  | cons x xs ih =>
    by_cases eq : x = d <;> simp [ih, eq]

private theorem minimal_iff_perm (hs : SparseState.summarize (ofSchedule s) = some input) :
    MinimalWrites scratch s cs ↔
      (input.origins.entries.map Prod.fst).Perm ((programWrites scratch cs).map AnyStorage.program) := by
  rw [List.perm_iff_count]
  constructor
  · intro h loc
    cases loc with
    | program d =>
      rw [count_program, h d, input.origins.unique.count]
      simp only [mem_keys hs, ne_eq, ite_not]
    | scratch r =>
      rw [List.count_eq_zero.mpr (no_scratch_key hs r), eq_comm, List.count_eq_zero]
      simp
  · intro h d
    rw [← count_program, ← h, input.origins.unique.count]
    simp only [mem_keys hs, ne_eq, ite_not]

/-- Each changed destination consumes a write. Equal lengths leave no writes
    for other destinations or for a second write to the same destination. -/
theorem write_checks_iff (hs : SparseState.summarize (ofSchedule s) = some input)
    (scratch : Scratch T) (cs : Copies T) :
    (input.origins.agreesOnProgram (Origins.execute (ofCopies scratch cs)) &&
      programWriteCount (ofCopies scratch cs) == input.origins.entries.length) = true ↔
    effect (ofSchedule s) = effect (ofCopies scratch cs) ∧ MinimalWrites scratch s cs := by
  rw [Bool.and_eq_true, Origins.agreesOnProgram_iff, beq_iff_eq, programWriteCount_eq]
  simp only [lookup_eq hs, Origins.execute_correct, execute_eq_origin, id_eq]
  constructor
  · rintro ⟨agree, len⟩
    have minimal : MinimalWrites scratch s cs := by
      apply (minimal_iff_perm hs).mpr
      apply perm_of_coverage input.origins.unique _ (by simp [len])
      intro loc mem
      cases loc with
      | scratch r => exact (no_scratch_key hs r mem).elim
      | program d =>
        have changed := (mem_keys hs d).mp mem
        apply List.mem_map_of_mem
        apply Decidable.byContradiction
        intro miss
        have zero := List.count_eq_zero.mpr miss
        rw [← countWrites_eq] at zero
        exact changed ((agree d changed).trans (unchanged_of_zero zero))
    refine ⟨funext fun d => ?_, minimal⟩
    by_cases same : effect (ofSchedule s) d = .program d
    · exact same.trans (unchanged_of_zero (by rw [minimal d, ite_eq_left same])).symm
    · exact agree d same
  · rintro ⟨eq, minimal⟩
    refine ⟨fun d _ => congrFun eq d, ?_⟩
    simpa using ((minimal_iff_perm hs).mp minimal).length_eq.symm

end JointVerification

/-- Joint verification characterizes the three guarantees for any candidate,
    independently of how the copies were selected or ordered. -/
theorem verifyJoint_correct (scratch : Scratch T) (s : Sequence T) (cs : Copies T) :
    verifyJoint scratch s cs = true ↔
      Correct scratch s cs ∧ Optimal scratch s cs ∧ MinimalWrites scratch s cs := by
  unfold verifyJoint
  cases hs : SparseState.summarize (ofSchedule s) with
  | none =>
    have invalid : inferTypes (ofSchedule s) = none := by
      simp [inferTypes, ← SparseState.summarize_correct, hs]
    exact ⟨fun h => (nomatch h),
      fun h => ((inferTypes_none_iff _).mp invalid h.1.2.1).elim⟩
  | some input =>
    rw [← and_assoc, JointVerification.correct_optimal_iff_reads hs]
    dsimp only
    cases checked : checkReads (requiredInputs input) (ofCopies scratch cs) with
    | none =>
      rw [← checkReads_correct, checked]
      simp
    | some origins =>
      obtain ⟨legal, rfl⟩ := (checkReads_eq_some ..).mp checked
      dsimp only
      rw [JointVerification.write_checks_iff hs]
      simp only [legal, and_true]

/-- An identity effect admits the empty trace as a refinement. Optimality
    therefore forbids even a first copy that writes only scratch. -/
theorem verifyJoint_empty_iff {scratch : Scratch T} {cs : Copies T}
    (h : verifyJoint scratch s cs = true) :
    cs = [] ↔ ∀ p, effect (ofSchedule s) p = .program p := by
  obtain ⟨correct, optimal, _⟩ := (verifyJoint_correct ..).mp h
  constructor
  · rintro rfl p
    exact congrFun correct.1 p
  · intro identity
    have empty : Refines (ofSchedule s) [] :=
      ⟨funext identity, correct.2.1, fun _ _ => trivial⟩
    have reads := (optimal [] empty).2.2 (fun _ => none) (by trivial)
    cases cs with
    | nil => rfl
    | cons c cs =>
      have impossible := reads.1 _ List.mem_cons_self
      contradiction

variable {scratch : Scratch T} {interferes : Interference T}
variable (safe : ScratchSafe interferes scratch) (refl : ∀ loc, interferes loc loc)
include safe refl

theorem verifyJoint_lowerSequence (s : Sequence T) (h : TypeConsistent s) :
    verifyJoint scratch s (lowerSequence s) = true :=
  (verifyJoint_correct ..).mpr
    ⟨lowerSequence_refines safe refl s h, fun _ ht => lowerSequence_optimal safe refl ht,
     lowerSequence_writes scratch h⟩

theorem lowerSequence_empty_iff (h : TypeConsistent s) :
    lowerSequence s = [] ↔ ∀ p, effect (ofSchedule s) p = .program p :=
  verifyJoint_empty_iff (verifyJoint_lowerSequence safe refl s h)

end CloverJIT
