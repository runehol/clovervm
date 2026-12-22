import CloverJIT.Inference

namespace CloverJIT

/-- Missing keys denote identity. Sources may repeat and can themselves be keys. -/
structure Origins (T : Target) where
  entries : List (AnyStorage T × AnyStorage T)
  unique : (entries.map Prod.fst).Nodup
  changed : ∀ e ∈ entries, e.1 ≠ e.2

variable {T : Target}

namespace Origins

def empty : Origins T := ⟨[], by simp, by simp⟩

def lookup (m : Origins T) (p : AnyStorage T) : AnyStorage T :=
  (m.entries.findSome? fun e => if e.1 = p then some e.2 else none).getD p

/-- Remove a previous write even when the new assignment restores the entry value. -/
def set (m : Origins T) (dst src : AnyStorage T) : Origins T :=
  let rest := m.entries.filter (fun e => decide (e.1 ≠ dst))
  have unique : (rest.map Prod.fst).Nodup :=
    (List.filter_sublist.map Prod.fst).nodup m.unique
  have changed : ∀ e ∈ rest, e.1 ≠ e.2 :=
    fun e h => m.changed e (List.mem_filter.mp h).1
  if same : dst = src then ⟨rest, unique, changed⟩
  else
    have fresh : dst ∉ rest.map Prod.fst := by
      intro h
      obtain ⟨e, mem, eq⟩ := List.mem_map.mp h
      exact (of_decide_eq_true (List.mem_filter.mp mem).2) eq
    ⟨(dst, src) :: rest, List.nodup_cons.mpr ⟨fresh, unique⟩, by
      intro e h
      rcases List.mem_cons.mp h with rfl | mem
      · exact same
      · exact changed e mem⟩

private theorem find_filter (es : List (AnyStorage T × AnyStorage T)) (dst p : AnyStorage T) :
    let read := fun e : AnyStorage T × AnyStorage T => if e.1 = p then some e.2 else none
    (es.filter (fun e => decide (e.1 ≠ dst))).findSome? read =
      if p = dst then none else es.findSome? read := by
  intro read
  by_cases same : p = dst
  · subst p
    simp [read]
  rw [ite_eq_right same]
  induction es with
  | nil => rfl
  | cons e es ih =>
    by_cases hit : e.1 = dst
    · rw [List.filter_cons_of_neg (by simp [hit]), List.findSome?_cons, ih]
      simp [read, hit, Ne.symm same]
    · rw [List.filter_cons_of_pos (by simp [hit]), List.findSome?_cons,
        List.findSome?_cons, ih]

theorem lookup_set (m : Origins T) (dst src p : AnyStorage T) :
    (m.set dst src).lookup p = if p = dst then src else m.lookup p := by
  simp only [set, lookup]
  split
  · subst src
    dsimp only
    rw [find_filter]
    by_cases h : p = dst <;> simp [h]
  · dsimp only
    rw [List.findSome?_cons, find_filter]
    by_cases h : p = dst
    · simp [h]
    · simp [h, Ne.symm h]

def executePhase (before : Origins T) (p : TracePhase T) : Origins T :=
  p.assignments.foldl (fun after a => after.set a.dst (before.lookup a.src)) before

theorem executePhase_correct (before : Origins T) (p : TracePhase T) :
    (before.executePhase p).lookup = CloverJIT.executePhase before.lookup p := by
  symm
  apply List.foldl_hom lookup
  intro after a
  funext loc
  exact (lookup_set after a.dst (before.lookup a.src) loc).symm

def execute (t : Trace T) : Origins T := t.foldl executePhase empty

theorem execute_correct (t : Trace T) :
    (execute t).lookup = CloverJIT.execute id t :=
  (List.foldl_hom lookup (l := t) (init := empty)
    (g₂ := CloverJIT.executePhase) (g₁ := executePhase)
    (fun before p => (executePhase_correct before p).symm)).symm

end Origins

structure SparseState (T : Target) where
  origins : Origins T
  requirements : Typing T

namespace SparseState

def toSymbolic (s : SparseState T) : SymbolicState T :=
  ⟨s.origins.lookup, s.requirements⟩

def step (s : SparseState T) (p : TracePhase T) : Option (SparseState T) := do
  let r ← collectRequirements s.requirements s.origins.lookup p
  return ⟨s.origins.executePhase p, r⟩

def summarize (t : Trace T) : Option (SparseState T) :=
  t.foldlM step ⟨.empty, fun _ => none⟩

theorem step_correct (s : SparseState T) (p : TracePhase T) :
    (s.step p).map toSymbolic = symbolicStep s.toSymbolic p := by
  cases h : collectRequirements s.requirements s.origins.lookup p <;>
    simp [step, symbolicStep, toSymbolic, h, Origins.executePhase_correct]

private theorem fold_correct (t : Trace T) (s : SparseState T) :
    (t.foldlM step s).map toSymbolic = t.foldlM symbolicStep s.toSymbolic := by
  induction t generalizing s with
  | nil => rfl
  | cons p rest ih =>
    rw [List.foldlM_cons, List.foldlM_cons, ← step_correct]
    cases s.step p with
    | none => rfl
    | some next => exact ih next

/-- Projection preserves both successful summaries and conflicting reads. -/
theorem summarize_correct (t : Trace T) :
    (summarize t).map toSymbolic = CloverJIT.summarize t :=
  fold_correct t ⟨.empty, fun _ => none⟩

end SparseState
end CloverJIT
