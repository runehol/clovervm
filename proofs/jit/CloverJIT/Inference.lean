import CloverJIT.Refinement

namespace CloverJIT

variable {T : Target}

def Extends (σ required : Typing T) : Prop :=
  ∀ loc ty, required loc = some ty → σ loc = some ty

def Satisfies (σ : Typing T) (result : Option (Typing T)) : Prop :=
  ∃ req, result = some req ∧ Extends σ req

structure SymbolicState (T : Target) where
  origins : AnyStorage T → AnyStorage T
  requirements : Typing T

private def demand (r : Typing T) (loc : AnyStorage T) (ty : T.AllocationType) :
    Option (Typing T) :=
  match r loc with
  | none => some fun x => if x = loc then some ty else r x
  | some old => if old = ty then some r else none

/-- Accumulate every read, including identities and discarded reads.
    The origin map is fixed for the entire parallel phase. -/
def collectRequirements (r : Typing T) (origins : AnyStorage T → AnyStorage T)
    (p : TracePhase T) : Option (Typing T) :=
  p.assignments.foldlM (fun acc a => demand acc (origins a.src) a.ty) r

def symbolicStep (s : SymbolicState T) (p : TracePhase T) : Option (SymbolicState T) := do
  let r ← collectRequirements s.requirements s.origins p
  return ⟨executePhase s.origins p, r⟩

def summarize (t : Trace T) : Option (SymbolicState T) :=
  t.foldlM symbolicStep ⟨id, fun _ => none⟩

def inferTypes (t : Trace T) : Option (Typing T) :=
  (summarize t).map (·.requirements)

private theorem demand_correct (r σ : Typing T) (loc : AnyStorage T) (ty : T.AllocationType) :
    Satisfies σ (demand r loc ty) ↔ Extends σ r ∧ σ loc = some ty := by
  unfold demand
  cases old : r loc with
  | none =>
    simp only [Satisfies, Option.some.injEq, exists_eq_left']
    constructor
    · intro h
      refine ⟨?_, h loc ty (by simp)⟩
      intro x t hx
      have ne : x ≠ loc := by
        intro eq
        simp [eq, old] at hx
      exact h x t (by simp [ne, hx])
    · rintro ⟨ext, read⟩ x t hx
      dsimp only at hx
      split at hx
      · subst x
        exact read.trans hx
      · exact ext x t hx
  | some prev =>
    by_cases same : prev = ty
    · subst prev
      simp [Satisfies]
      exact fun h => h loc ty old
    · simp only [ite_eq_right same]
      constructor
      · rintro ⟨_, h, _⟩
        cases h
      · rintro ⟨ext, read⟩
        exact (same (Option.some.inj ((ext loc prev old).symm.trans read))).elim

theorem collectRequirements_correct (r σ : Typing T) (origins : AnyStorage T → AnyStorage T)
    (p : TracePhase T) :
    Satisfies σ (collectRequirements r origins p) ↔
      Extends σ r ∧ PhaseReads (σ ∘ origins) p := by
  unfold collectRequirements PhaseReads
  induction p.assignments generalizing r with
  | nil => simp [Satisfies]
  | cons a rest ih =>
    have step := demand_correct r σ (origins a.src) a.ty
    rw [List.foldlM_cons]
    cases h : demand r (origins a.src) a.ty with
    | none =>
      rw [h] at step
      constructor
      · rintro ⟨_, bad, _⟩
        cases bad
      · rintro ⟨ext, reads⟩
        obtain ⟨_, bad, _⟩ := step.mpr ⟨ext, reads a (by simp)⟩
        cases bad
    | some next =>
      rw [h] at step
      simp only [Satisfies, Option.some.injEq, exists_eq_left'] at step
      simp [ih, step, and_assoc]

private theorem fold_origins (t : Trace T) (s out : SymbolicState T)
    (h : t.foldlM symbolicStep s = some out) : out.origins = execute s.origins t := by
  induction t generalizing s with
  | nil =>
    simp at h
    subst out
    rfl
  | cons p rest ih =>
    rw [List.foldlM_cons] at h
    cases hr : collectRequirements s.requirements s.origins p with
    | none => simp [symbolicStep, hr] at h
    | some r =>
      exact ih ⟨executePhase s.origins p, r⟩ (by simpa [symbolicStep, hr] using h)

theorem summarize_origins {t : Trace T} {s : SymbolicState T}
    (h : summarize t = some s) : s.origins = execute id t :=
  fold_origins t _ s h

-- At each phase the concrete typing is the incoming typing applied to
-- the current origins. The prefix has already imposed its requirements.
private theorem fold_correct (t : Trace T) (s : SymbolicState T) (σ : Typing T) :
    Satisfies σ ((t.foldlM symbolicStep s).map (·.requirements)) ↔
      Extends σ s.requirements ∧ TraceReads (σ ∘ s.origins) t := by
  induction t generalizing s with
  | nil => simp [Satisfies, TraceReads]
  | cons p rest ih =>
    have step := collectRequirements_correct s.requirements σ s.origins p
    rw [List.foldlM_cons]
    cases hr : collectRequirements s.requirements s.origins p with
    | none =>
      rw [hr] at step
      constructor
      · rintro ⟨_, bad, _⟩
        simp [symbolicStep, hr] at bad
      · rintro ⟨ext, reads⟩
        obtain ⟨_, bad, _⟩ := step.mpr ⟨ext, reads.1⟩
        cases bad
    | some r =>
      have commute : σ ∘ executePhase s.origins p = executePhase (σ ∘ s.origins) p := by
        funext loc
        simp only [Function.comp_apply, executePhase_eq_lookup]
      rw [hr] at step
      simp only [Satisfies, Option.some.injEq, exists_eq_left'] at step
      simp [symbolicStep, hr, ih, step, commute, TraceReads, and_assoc]

theorem inferTypes_correct (t : Trace T) (σ : Typing T) :
    Satisfies σ (inferTypes t) ↔ TraceReads σ t := by
  have empty : Extends σ (fun _ => none) := by simp [Extends]
  simpa [inferTypes, summarize, empty] using fold_correct t ⟨id, fun _ => none⟩ σ

/-- The inferred typing is itself admissible and is extended by every legal input. -/
theorem inferTypes_minimum {t : Trace T} {r : Typing T} (h : inferTypes t = some r) :
    TraceReads r t ∧ ∀ σ, TraceReads σ t → Extends σ r := by
  constructor
  · exact (inferTypes_correct t r).mp ⟨r, h, fun _ _ read => read⟩
  · intro σ reads
    simpa [Satisfies, h] using (inferTypes_correct t σ).mpr reads

theorem inferTypes_isSome_iff (t : Trace T) :
    (inferTypes t).isSome = true ↔ TypeConsistentTrace t := by
  rw [Option.isSome_iff_exists]
  constructor
  · rintro ⟨r, h⟩
    exact ⟨r, (inferTypes_minimum h).1⟩
  · rintro ⟨σ, reads⟩
    obtain ⟨r, h, _⟩ := (inferTypes_correct t σ).mpr reads
    exact ⟨r, h⟩

theorem inferTypes_none_iff (t : Trace T) :
    inferTypes t = none ↔ ¬ TypeConsistentTrace t := by
  rw [← inferTypes_isSome_iff]
  simp

end CloverJIT
