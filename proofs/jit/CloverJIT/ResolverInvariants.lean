import CloverJIT.Resolver

namespace CloverJIT

variable {cls : RegisterClass} {ps : List (PendingAssignment cls)}

theorem selected_perm {α : Type} (ps : List α) (i : Fin ps.length) :
    ps.Perm (ps.get i :: ps.eraseIdx i.val) := by
  induction ps with
  | nil => exact Fin.elim0 i
  | cons a tail ih =>
    cases i using Fin.cases with
    | zero => exact List.Perm.refl _
    | succ j => exact ((ih j).cons a).trans (.swap _ _ _)

-- Counting by removal: each distinct required item consumes one entry of ys.
private theorem perm_of_coverage {α : Type} {xs ys : List α}
    (unique : xs.Nodup) (cover : xs ⊆ ys) (len : xs.length = ys.length) :
    xs.Perm ys := by
  induction xs generalizing ys with
  | nil =>
    have := List.length_eq_zero_iff.mp len.symm
    subst ys
    exact .nil
  | cons x xs ih =>
    obtain ⟨absent, nd⟩ := List.nodup_cons.mp unique
    obtain ⟨i, rfl⟩ := List.mem_iff_get.mp (show x ∈ ys from cover List.mem_cons_self)
    have perm := selected_perm ys i
    have tail : xs ⊆ ys.eraseIdx i.val := by
      intro y hy
      have mem := perm.mem_iff.mp (cover (List.mem_cons_of_mem _ hy))
      exact (List.mem_cons.mp mem).resolve_left fun eq => absent (eq ▸ hy)
    have size : xs.length = (ys.eraseIdx i.val).length := by
      rw [List.length_eraseIdx_of_lt i.isLt, ← len]
      simp
    exact ((ih nd tail size).cons _).trans perm.symm

/-- When all writes are blocked, the source multiset is exactly the destination
    multiset. With distinct destinations this describes disjoint cycles. -/
theorem ValidPending.cycles (v : ValidPending ps) (stuck : ∀ a ∈ ps, a.ready = false) :
    (ps.map PendingAssignment.src).Perm (ps.map fun a => a.dst.embed) := by
  apply List.Perm.symm
  apply perm_of_coverage
  · simpa [List.Nodup, List.pairwise_map, Function.comp_def] using v.unique
  · intro loc hl
    obtain ⟨a, ha, rfl⟩ := List.mem_map.mp hl
    apply Decidable.byContradiction
    intro miss
    have ready := (v.readiness a ha).mpr fun b hb eq => miss (List.mem_map.mpr ⟨b, hb, eq⟩)
    simp [stuck a ha] at ready
  · simp

theorem ValidPending.saved_free (v : ValidPending ps) (stuck : ∀ a ∈ ps, a.ready = false) :
    ∀ a ∈ ps, a.src ≠ .reg (.inr .saved) := by
  intro a ha eq
  have mem := (v.cycles stuck).mem_iff.mp (List.mem_map.mpr ⟨a, ha, eq⟩)
  simp at mem

theorem ValidPending.perm {qs : List (PendingAssignment cls)} (v : ValidPending ps)
    (p : ps.Perm qs) : ValidPending qs := by
  constructor
  · exact (p.map _).nodup_iff.mp v.unique
  · exact fun a ha => v.noIdentity a (p.mem_iff.mpr ha)
  · exact fun a ha => v.noTemporary a (p.mem_iff.mpr ha)
  · intro a ha
    rw [v.readiness a (p.mem_iff.mpr ha)]
    simp only [p.mem_iff]

namespace Resolver

variable {a : PendingAssignment cls} {rest : List (PendingAssignment cls)}

theorem remaining_valid (v : ValidPending (a :: rest)) : ValidPending (remaining a rest) := by
  constructor
  · rw [remaining_dsts]
    exact (List.nodup_cons.mp v.unique).2
  · rw [remaining_eq]
    simp only [List.forall_mem_map]
    intro b hb
    rcases redirected_cases a b.src with eq | ⟨_, eq⟩ | ⟨_, eq⟩
    · rw [eq]; exact v.noIdentity b (List.mem_cons_of_mem _ hb)
    · rw [eq]; exact surviving_dst v hb
    · rw [eq]; exact (embed_ne_scratch _ _).symm
  · rw [remaining_eq]
    simp only [List.forall_mem_map]
    intro b hb
    exact redirected_noTemporary a (v.noTemporary b (List.mem_cons_of_mem _ hb))
  · rw [remaining_eq]
    simp only [List.forall_mem_map, Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq,
      Bool.not_eq_true', List.any_eq_false, survivors_eq]
    intro b hb
    rw [v.readiness b (List.mem_cons_of_mem _ hb)]
    by_cases same : a.src = b.dst.embed
    · simp [same]
    · rw [readers_unchanged v hb same]
      simp [Ne.symm same]

end Resolver

theorem step_preserves_valid (h : ps ≠ []) (valid : ValidPending ps) :
    ValidPending (step ps h).remaining :=
  Resolver.remaining_valid (valid.perm (selected_perm ps (select ps h)))

end CloverJIT
