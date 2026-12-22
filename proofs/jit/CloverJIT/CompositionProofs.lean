import CloverJIT.Composition
import CloverJIT.Refinement

namespace CloverJIT

variable {T : Target} {ty : T.AllocationType} {σ : Typing T}
  {p : ParallelTransfer T} {s : Sequence T} {dst : T.ProgramStorage}

private theorem lookup_program (p : ParallelTransfer T) (dst : T.ProgramStorage) :
    lookup (ofPhase p) (.program dst) =
      match p.assignments.find? (fun a => decide (a.dst.storage = dst)) with
      | some a => .program a.src.storage
      | none => .program dst := by
  simp only [lookup, ofPhase, List.find?_map, Function.comp_def, AnyStorage.program.injEq]
  cases p.assignments.find? (fun a => decide (a.dst.storage = dst)) <;> rfl

private theorem phase_reads_iff :
    PhaseReads σ (ofPhase p) ↔ ∀ a ∈ p.assignments, σ (.program a.src.storage) = some a.ty := by
  simp [PhaseReads, ofPhase]

/-- When a typed query agrees with the outgoing state, the first storage
    match must also have the queried type. -/
theorem typedLookup_storage (reads : PhaseReads σ (ofPhase p)) (d : ProgramLocation T ty)
    (typed : executePhase σ (ofPhase p) (.program d.storage) = some ty) :
    AnyStorage.program (typedLookup p d).storage = lookup (ofPhase p) (.program d.storage) := by
  rw [executePhase_eq_lookup, lookup_program] at typed
  rw [lookup_program]
  replace reads := phase_reads_iff.mp reads
  unfold typedLookup
  generalize p.assignments = as at *
  induction as with
  | nil => rfl
  | cons a as ih =>
    by_cases hit : a.dst.storage = d.storage
    · simp [hit, reads a (by simp)] at typed
      subst ty
      simp [hit]
    · simp [hit] at typed ⊢
      exact ih typed (fun b hb => reads b (by simp [hb]))

theorem typedOrigin_storage (reads : TraceReads σ (ofSchedule s)) (d : ProgramLocation T ty)
    (typed : execute σ (ofSchedule s) (.program d.storage) = some ty) :
    AnyStorage.program (typedOrigin s d).storage = origin (ofSchedule s) (.program d.storage) := by
  induction s generalizing σ with
  | nil => rfl
  | cons p s ih =>
    obtain ⟨first, rest⟩ := reads
    have tail := ih rest typed
    change AnyStorage.program (typedLookup p (typedOrigin s d)).storage =
      lookup (ofPhase p) (origin (ofSchedule s) (.program d.storage))
    rw [← tail]
    apply typedLookup_storage first
    rw [tail, ← execute_eq_origin (executePhase σ (ofPhase p))]
    exact typed

private theorem lastWriter_cons :
    lastWriter (p :: s) dst = (lastWriter s dst).or
      (p.assignments.find? fun a => decide (a.dst.storage = dst)) := by
  simp [lastWriter, List.findSomeRev?_eq_findSome?_reverse, List.findSome?_append]

theorem origin_of_unwritten (miss : lastWriter s dst = none) :
    origin (ofSchedule s) (.program dst) = .program dst := by
  induction s with
  | nil => rfl
  | cons p s ih =>
    rw [lastWriter_cons] at miss
    cases h : lastWriter s dst with
    | some a => simp [h] at miss
    | none =>
      rw [h] at miss
      change (p.assignments.find? fun a => decide (a.dst.storage = dst)) = none at miss
      change lookup (ofPhase p) (origin (ofSchedule s) (.program dst)) = _
      rw [ih h, lookup_program, miss]

theorem lastWriter_typed {a : Transfer T} (reads : TraceReads σ (ofSchedule s))
    (found : lastWriter s dst = some a) :
    execute σ (ofSchedule s) (.program dst) = some a.ty := by
  induction s generalizing σ with
  | nil => contradiction
  | cons p s ih =>
    obtain ⟨first, rest⟩ := reads
    rw [lastWriter_cons] at found
    cases h : lastWriter s dst with
    | some b =>
      simp [h] at found
      subst b
      exact ih rest h
    | none =>
      rw [h] at found
      change (p.assignments.find? fun b => decide (b.dst.storage = dst)) = some a at found
      change execute (executePhase σ (ofPhase p)) (ofSchedule s) (.program dst) = _
      rw [execute_eq_origin, origin_of_unwritten h, executePhase_eq_lookup, lookup_program, found]
      exact phase_reads_iff.mp first a (List.mem_of_find?_eq_some found)

private theorem writer_origin {a : Transfer T} (reads : TraceReads σ (ofSchedule s))
    (found : lastWriter s dst = some a) :
    AnyStorage.program (typedOrigin s a.dst).storage = scheduledEffect s dst ∧
    σ (.program (typedOrigin s a.dst).storage) = some a.ty := by
  have typed := lastWriter_typed reads found
  have eq := lastWriter_storage found
  have agree := typedOrigin_storage reads a.dst (by rw [eq]; exact typed)
  rw [eq] at agree
  exact ⟨agree, by rw [agree, ← execute_eq_origin σ]; exact typed⟩

/-- Every retained transfer reads its scheduled origin at the required type. -/
theorem composedAssignment_spec (reads : TraceReads σ (ofSchedule s))
    {a : Transfer T} (mem : a ∈ composedAssignments s) :
    AnyStorage.program a.src.storage = scheduledEffect s a.dst.storage ∧
    σ (.program a.src.storage) = some a.ty := by
  obtain ⟨d, _, hit⟩ := List.mem_filterMap.mp mem
  rw [(composeAt_storage hit).1]
  obtain ⟨writer, found, result⟩ := Option.bind_eq_some_iff.mp hit
  dsimp only at result
  split at result
  · contradiction
  · cases result
    exact writer_origin reads found

private theorem mem_distinctDestinations {a : Transfer T} (found : lastWriter s dst = some a) :
    dst ∈ distinctDestinations s := by
  have eq := lastWriter_storage found
  rw [lastWriter, List.findSomeRev?_eq_findSome?_reverse] at found
  obtain ⟨pre, p, post, split, hit, _⟩ := List.findSome?_eq_some_iff.mp found
  have mem : p ∈ s := List.mem_reverse.mp (by rw [split]; simp)
  rw [distinctDestinations, List.mem_eraseDups]
  exact List.mem_flatMap.mpr ⟨p, mem, List.mem_map.mpr ⟨a, List.mem_of_find?_eq_some hit, eq⟩⟩

/-- A missing destination was either untouched or restored to its initial value. -/
theorem composed_miss (reads : TraceReads σ (ofSchedule s))
    (miss : ∀ a ∈ composedAssignments s, a.dst.storage ≠ dst) :
    scheduledEffect s dst = .program dst := by
  cases found : lastWriter s dst with
  | none => exact origin_of_unwritten found
  | some a =>
    have eq := lastWriter_storage found
    by_cases id : a.dst.storage = (typedOrigin s a.dst).storage
    · rw [← (writer_origin reads found).1, ← id, eq]
    · have hit : composeAt s dst = some ⟨a.ty, a.dst, typedOrigin s a.dst⟩ := by
        simp [composeAt, found, id]
      exact False.elim (miss _ (List.mem_filterMap.mpr
        ⟨dst, mem_distinctDestinations found, hit⟩) eq)

theorem compose_effect (s : Sequence T) (h : TypeConsistent s) :
    scheduledEffect s = scheduledEffect [(compose s).val] := by
  obtain ⟨σ, reads⟩ := h
  funext d
  change scheduledEffect s d = lookup (ofPhase (compose s).val) (.program d)
  rw [lookup_program]
  cases hit : (compose s).val.assignments.find? (fun a => decide (a.dst.storage = d)) with
  | none =>
    apply composed_miss reads
    intro a mem eq
    exact List.find?_eq_none.mp hit a mem (decide_eq_true eq)
  | some a =>
    have eq := List.find?_some hit
    have spec := (composedAssignment_spec reads (List.mem_of_find?_eq_some hit)).1
    rw [of_decide_eq_true eq] at spec
    exact spec.symm

theorem compose_refines (s : Sequence T) (h : TypeConsistent s) :
    Refines (ofSchedule s) (ofSchedule [(compose s).val]) := by
  refine ⟨compose_effect s h, h, ?_⟩
  intro σ reads
  exact ⟨phase_reads_iff.mpr (fun _ mem => (composedAssignment_spec reads mem).2), trivial⟩

end CloverJIT
