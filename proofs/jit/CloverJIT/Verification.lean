import CloverJIT.InferenceProofs
import CloverJIT.SparseOrigins

namespace CloverJIT

variable {T : Target}

/-- Check every read against the incoming type of its origin before applying any write. -/
def checkPhase (σ : Typing T) (m : Origins T) (p : TracePhase T) : Option (Origins T) :=
  if p.assignments.all (fun a => σ (m.lookup a.src) == some a.ty)
  then some (m.executePhase p)
  else none

def checkReads (σ : Typing T) (t : Trace T) : Option (Origins T) :=
  t.foldlM (checkPhase σ) .empty

private theorem checkFold_correct (σ : Typing T) (t : Trace T) (m out : Origins T) :
    t.foldlM (checkPhase σ) m = some out ↔
      TraceReads (σ ∘ m.lookup) t ∧ t.foldl Origins.executePhase m = out := by
  induction t generalizing m with
  | nil => simp [TraceReads]
  | cons p rest ih =>
    have legal : p.assignments.all (fun a => σ (m.lookup a.src) == some a.ty) = true ↔
        PhaseReads (σ ∘ m.lookup) p := by simp [PhaseReads]
    have commute : σ ∘ (m.executePhase p).lookup = executePhase (σ ∘ m.lookup) p := by
      funext loc
      simp only [Origins.executePhase_correct, Function.comp_apply, executePhase_eq_lookup]
    rw [List.foldlM_cons]
    by_cases ok : p.assignments.all (fun a => σ (m.lookup a.src) == some a.ty) = true
    · simp [checkPhase, legal, legal.mp ok, ih, commute, TraceReads]
    · simp [checkPhase, legal, mt legal.mpr ok, TraceReads]

theorem checkReads_eq_some (σ : Typing T) (t : Trace T) (out : Origins T) :
    checkReads σ t = some out ↔ TraceReads σ t ∧ Origins.execute t = out :=
  checkFold_correct σ t .empty out

theorem checkReads_correct (σ : Typing T) (t : Trace T) :
    (checkReads σ t).isSome = true ↔ TraceReads σ t := by
  simp [Option.isSome_iff_exists, checkReads_eq_some]

namespace Origins

/-- The list contains exactly the nonidentity lookups. -/
theorem mem_iff (m : Origins T) (dst src : AnyStorage T) :
    (dst, src) ∈ m.entries ↔ m.lookup dst = src ∧ dst ≠ src := by
  obtain ⟨es, unique, changed⟩ := m
  simp only [lookup]
  induction es with
  | nil => simp
  | cons e es ih =>
    obtain ⟨fresh, rest⟩ := List.nodup_cons.mp unique
    obtain ⟨k, v⟩ := e
    by_cases hit : k = dst
    · subst k
      have ne : dst ≠ v := changed (dst, v) (by simp)
      have miss : (dst, src) ∉ es :=
        fun h => fresh (List.mem_map.mpr ⟨(dst, src), h, rfl⟩)
      simp [miss, eq_comm]
      exact fun eq => eq ▸ ne
    · have tail := ih rest (fun x hx => changed x (List.mem_cons_of_mem _ hx))
      simp [hit, Ne.symm hit, tail]

/-- One direction checks only the program keys present in the first map. -/
def agreesOnProgram (a b : Origins T) : Bool :=
  a.entries.all fun (dst, src) =>
    match dst with
    | .program _ => b.lookup dst == src
    | .scratch _ => true

theorem agreesOnProgram_iff (a b : Origins T) :
    a.agreesOnProgram b = true ↔
      ∀ p, a.lookup (.program p) ≠ .program p →
        a.lookup (.program p) = b.lookup (.program p) := by
  rw [agreesOnProgram, List.all_eq_true]
  constructor
  · intro h p ne
    have entry := (a.mem_iff (.program p) _).mpr ⟨rfl, Ne.symm ne⟩
    exact (eq_of_beq (h _ entry)).symm
  · rintro h ⟨dst, src⟩ entry
    cases dst with
    | scratch => rfl
    | program p =>
      obtain ⟨eq, ne⟩ := (a.mem_iff _ _).mp entry
      subst src
      exact beq_iff_eq.mpr (h p (Ne.symm ne)).symm

theorem agree_both_iff (a b : Origins T) :
    (a.agreesOnProgram b && b.agreesOnProgram a) = true ↔
      ∀ p, a.lookup (.program p) = b.lookup (.program p) := by
  rw [Bool.and_eq_true, agreesOnProgram_iff, agreesOnProgram_iff]
  constructor
  · rintro ⟨ab, ba⟩ p
    by_cases left : a.lookup (.program p) = .program p
    · by_cases right : b.lookup (.program p) = .program p
      · exact left.trans right.symm
      · exact (ba p right).symm
    · exact ab p left
  · exact fun h => ⟨fun p _ => h p, fun p _ => (h p).symm⟩

end Origins

/-- Check ordinary refinement under the minimum typing of the input.
    Compare the union of program keys without constructing it. -/
def verifyRefinement (input output : Trace T) : Bool :=
  match SparseState.summarize input with
  | none => false
  | some s =>
    match checkReads s.requirements output with
    | none => false
    | some m => s.origins.agreesOnProgram m && m.agreesOnProgram s.origins

private theorem refines_iff_minimum {a : Trace T} {r : Typing T}
    (h : inferTypes a = some r) (b : Trace T) :
    Refines a b ↔ effect a = effect b ∧ TraceReads r b := by
  rw [refines_iff_requirements, ← inferTypes_correct]
  simp [h, Satisfies]

theorem verifyRefinement_correct (input output : Trace T) :
    verifyRefinement input output = true ↔ Refines input output := by
  have summary := SparseState.summarize_correct input
  unfold verifyRefinement
  cases hs : SparseState.summarize input with
  | none =>
    have invalid : inferTypes input = none := by simp [inferTypes, ← summary, hs]
    exact ⟨fun h => (nomatch h), fun h => ((inferTypes_none_iff input).mp invalid h.2.1).elim⟩
  | some s =>
    have success : summarize input = some s.toSymbolic := by rw [← summary, hs]; rfl
    have inferred : inferTypes input = some s.requirements := by rw [inferTypes, success]; rfl
    rw [refines_iff_minimum inferred]
    dsimp only
    cases checked : checkReads s.requirements output with
    | none =>
      rw [← checkReads_correct, checked]
      simp only [Option.isSome_none, Bool.false_eq_true, and_false]
    | some m =>
      obtain ⟨legal, rfl⟩ := (checkReads_eq_some ..).mp checked
      have origins : s.origins.lookup = execute id input := summarize_origins success
      dsimp only
      rw [Origins.agree_both_iff, origins, Origins.execute_correct]
      simp only [execute_eq_origin, id_eq, legal, and_true]
      exact ⟨fun h => funext h, fun h => congrFun h⟩

end CloverJIT
