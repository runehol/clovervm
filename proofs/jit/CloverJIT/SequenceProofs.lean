import CloverJIT.CompositionProofs
import CloverJIT.ResolverProofs

namespace CloverJIT

variable {T : Target} {scratch : Scratch T} {interferes : Interference T}
  {s : Sequence T} {t : Trace T}

def Correct (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  Refines (ofSchedule s) (ofCopies scratch cs)

def Optimal (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  ∀ t : Trace T, Refines (ofSchedule s) t → Refines t (ofCopies scratch cs)

def MinimalWrites (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Prop :=
  ∀ d, countWrites scratch cs d =
    if effect (ofSchedule s) d = .program d then 0 else 1

/-- An identity effect admits the empty trace as a refinement. Optimality
    therefore forbids even a first copy that writes only scratch. -/
theorem correct_optimal_empty_iff {cs : Copies T}
    (correct : Correct scratch s cs) (optimal : Optimal scratch s cs) :
    cs = [] ↔ ∀ p, effect (ofSchedule s) p = .program p := by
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

/-- Composition retains exactly the cells whose final origin changed. -/
theorem mem_compose_iff (h : TypeConsistent s) (d : T.ProgramStorage) :
    d ∈ (compose s).val.assignments.map (·.dst.storage) ↔
      effect (ofSchedule s) d ≠ .program d := by
  constructor
  · intro mem
    obtain ⟨a, ha, rfl⟩ := List.mem_map.mp mem
    rw [(compose_refines s h).1]
    exact (compose s).changed ha
  · intro changed
    apply Decidable.byContradiction
    intro miss
    obtain ⟨_, reads⟩ := h
    exact changed (composed_miss reads fun a ha eq => miss (List.mem_map.mpr ⟨a, ha, eq⟩))

/-- The write count is structural. Only the input schedule needs a legal typing. -/
theorem lowerSequence_writes (scratch : Scratch T) (h : TypeConsistent s) (d : T.ProgramStorage) :
    countWrites scratch (lowerSequence s) d =
      if effect (ofSchedule s) d = .program d then 0 else 1 := by
  rw [lowerSequence, resolve_countWrites, (compose s).val.unique.count]
  simp only [mem_compose_iff h, ne_eq, ite_not]

variable (safe : ScratchSafe interferes scratch) (refl : ∀ loc, interferes loc loc)
include safe refl

theorem lowerSequence_refines (s : Sequence T) (h : TypeConsistent s) :
    Refines (ofSchedule s) (ofCopies scratch (lowerSequence s)) :=
  let comp := compose_refines s h
  comp.trans (resolve_refines safe refl _ comp.consistent)

theorem lowerSequence_optimal (h : Refines (ofSchedule s) t) :
    Refines t (ofCopies scratch (lowerSequence s)) :=
  let opt := compose_optimal h
  opt.trans (resolve_refines safe refl _ opt.consistent)

theorem lowerSequence_empty_iff (h : TypeConsistent s) :
    lowerSequence s = [] ↔ ∀ p, effect (ofSchedule s) p = .program p :=
  correct_optimal_empty_iff (lowerSequence_refines safe refl s h)
    (fun _ ht => lowerSequence_optimal safe refl ht)

theorem lowerSequence_locations (h : TypeConsistent s) (d : T.ProgramStorage) :
    Mentions (ofCopies scratch (lowerSequence s)) d → Mentions (ofSchedule s) d :=
  (lowerSequence_refines safe refl s h).locations d

theorem lowerSequence_scratchIndependent (h : TypeConsistent s) :
    ScratchIndependent (ofCopies scratch (lowerSequence s)) :=
  (lowerSequence_refines safe refl s h).scratchIndependent h.scratchIndependent

/-- Partitions may split a schedule between phases. Each suffix starts with
    a fresh scratch state but inherits the program typing from its prefix. -/
theorem lowerParts_refines (parts : List (Sequence T)) (h : TypeConsistent parts.flatten) :
    Refines (ofSchedule parts.flatten) (ofCopies scratch (parts.flatMap lowerSequence)) := by
  induction parts with
  | nil => exact ⟨rfl, h, fun _ reads => reads⟩
  | cons p parts ih =>
    have valid : TypeConsistentTrace (ofSchedule p ++ ofSchedule parts.flatten) := by
      simpa only [TypeConsistent, ofSchedule, List.flatten_cons, List.map_append] using h
    obtain ⟨σ, reads⟩ := valid
    obtain ⟨first, later⟩ := (TraceReads.append_iff _ _ _).mp reads
    have suffix : TypeConsistent parts.flatten := ⟨_, later⟩
    have front := lowerSequence_refines safe refl p ⟨σ, first⟩
    have step := front.append suffix.scratchIndependent ⟨σ, reads⟩
    simpa only [ofSchedule, ofCopies, List.flatten_cons, List.flatMap_cons, List.map_append]
      using step.continue (ih suffix)

theorem joint_refines_parts (parts : List (Sequence T)) (h : TypeConsistent parts.flatten) :
    Refines (ofCopies scratch (parts.flatMap lowerSequence))
      (ofCopies scratch (lowerSequence parts.flatten)) :=
  lowerSequence_optimal safe refl (lowerParts_refines safe refl parts h)

end CloverJIT
