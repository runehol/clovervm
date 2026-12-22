import CloverJIT.Composition
import CloverJIT.InferenceProofs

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

theorem Extends.antisymm {τ : Typing T} (h : Extends σ τ) (rev : Extends τ σ) : σ = τ := by
  funext loc
  cases hs : σ loc with
  | some ty => exact (rev loc ty hs).symm
  | none =>
    cases ht : τ loc with
    | none => rfl
    | some ty => exact hs.symm.trans (h loc ty ht)

theorem scheduledEffect_of_mem {a : Transfer T} (mem : a ∈ p.assignments) :
    scheduledEffect [p] a.dst.storage = .program a.src.storage := by
  change lookup (ofPhase p) (.program a.dst.storage) = _
  rw [lookup_program]
  have unique := p.unique
  generalize p.assignments = as at *
  induction as with
  | nil => contradiction
  | cons b as ih =>
    obtain ⟨fresh, rest⟩ := List.nodup_cons.mp unique
    rcases List.mem_cons.mp mem with rfl | tail
    · simp
    · have ne : b.dst.storage ≠ a.dst.storage :=
        fun eq => fresh (List.mem_map.mpr ⟨a, tail, eq.symm⟩)
      simp [ne]
      exact ih tail rest

/-- Each normalized read supplies a changed destination. -/
theorem NormalizedTransfer.changed (n : NormalizedTransfer T)
    {a : Transfer T} (mem : a ∈ n.val.assignments) :
    scheduledEffect [n.val] a.dst.storage ≠ .program a.dst.storage := by
  rw [scheduledEffect_of_mem mem]
  exact fun eq => n.property a mem (AnyStorage.program.inj eq).symm

/-- The incoming origin of a changed destination already has a type.
    Extending a legal typing cannot change it. -/
theorem Extends.origin_eq {r : Typing T} {t : Trace T} (ext : Extends σ r)
    (reads : TraceReads r t) {d : T.ProgramStorage} (changed : effect t d ≠ .program d) :
    r (effect t d) = σ (effect t d) := by
  obtain ⟨_, hit⟩ := Option.ne_none_iff_exists'.mp (reads.origin_typed (.program d) changed)
  exact hit.trans (ext _ _ hit).symm

/-- Among refinements of the same input, a normalized phase needs only
    origins that every other refinement must also read. -/
theorem NormalizedTransfer.optimal (n : NormalizedTransfer T) {input t : Trace T}
    (norm : Refines input (ofSchedule [n.val])) (h : Refines input t) :
    Refines t (ofSchedule [n.val]) := by
  have same := h.1.symm.trans norm.1
  obtain ⟨common, legal⟩ := h.2.1
  obtain ⟨r, inferred, ext⟩ := (inferTypes_correct t common).mpr (h.2.2 common legal)
  have reads := (inferTypes_minimum inferred).1
  refine ⟨same, h.consistent, ?_⟩
  intro τ valid
  refine ⟨phase_reads_iff.mpr ?_, trivial⟩
  intro a mem
  have changed : effect t a.dst.storage ≠ .program a.dst.storage := by
    rw [same]
    exact n.changed mem
  have agree := ((inferTypes_minimum inferred).2 τ valid).origin_eq reads changed
  have commonEq := ext.origin_eq reads changed
  have src : effect t a.dst.storage = .program a.src.storage :=
    (congrFun same _).trans (scheduledEffect_of_mem mem)
  rw [src] at agree commonEq
  exact agree.symm.trans (commonEq.trans (phase_reads_iff.mp (norm.2.2 common legal).1 a mem))

theorem compose_optimal {t : Trace T} (h : Refines (ofSchedule s) t) :
    Refines t (ofSchedule [(compose s).val]) :=
  (compose s).optimal (compose_refines s h.2.1) h

theorem NormalizedTransfer.requirements_eq (n : NormalizedTransfer T) {out : Trace T}
    (h : Refines (ofSchedule [n.val]) out) :
    inferTypes out = inferTypes (ofSchedule [n.val]) := by
  have back := n.optimal ⟨rfl, h.2.1, fun _ reads => reads⟩ h
  obtain ⟨_, a, b, ha, hb, ext⟩ := refines_iff_requirements.mp h
  have rev := (inferTypes_minimum ha).2 b (back.2.2 b (inferTypes_minimum hb).1)
  rw [ha, hb, ext.antisymm rev]

def changes (input : SymbolicState T) (d : T.ProgramStorage) : Option (AnyStorage T) :=
  let src := input.origins (.program d)
  if src = .program d then none else some src

def NeededOrigin (input : SymbolicState T) (loc : AnyStorage T) : Prop :=
  ∃ d, changes input d = some loc

/-- Specification only. The verifier can search the finite sparse origins. -/
noncomputable def optimalRequirements (input : SymbolicState T) : Typing T := by
  classical
  exact fun loc => if NeededOrigin input loc then input.requirements loc else none

theorem neededOrigin_iff {input : SymbolicState T} {t : Trace T}
    (summary : summarize t = some input) (loc : AnyStorage T) :
    NeededOrigin input loc ↔ ∃ d, effect t d ≠ .program d ∧ effect t d = loc := by
  unfold NeededOrigin
  apply exists_congr
  intro d
  simp only [changes, summarize_origins summary, execute_eq_origin, id_eq, effect]
  split <;> simp_all

theorem compose_requirements {input : SymbolicState T}
    (summary : summarize (ofSchedule s) = some input) :
    inferTypes (ofSchedule [(compose s).val]) = some (optimalRequirements input) := by
  have inferred : inferTypes (ofSchedule s) = some input.requirements := by
    simp [inferTypes, summary]
  have reads := (inferTypes_minimum inferred).1
  have comp := compose_refines s ⟨_, reads⟩
  obtain ⟨r, hr, ext⟩ := (inferTypes_correct _ _).mpr (comp.2.2 _ reads)
  obtain ⟨legal, least⟩ := inferTypes_minimum hr
  rw [hr]
  apply congrArg some
  apply Extends.antisymm
  · intro loc ty hit
    unfold optimalRequirements at hit
    split at hit
    next needed =>
      obtain ⟨d, changed, eq⟩ := (neededOrigin_iff summary loc).mp needed
      rw [comp.1] at changed eq
      rw [← eq, ext.origin_eq legal changed, eq]
      exact hit
    · contradiction
  · apply least
    refine ⟨phase_reads_iff.mpr ?_, trivial⟩
    intro a mem
    have needed : NeededOrigin input (.program a.src.storage) := by
      rw [neededOrigin_iff summary, comp.1]
      exact ⟨_, (compose s).changed mem, scheduledEffect_of_mem mem⟩
    rw [optimalRequirements, ite_eq_left needed]
    exact phase_reads_iff.mp (comp.2.2 _ reads).1 a mem

end CloverJIT
