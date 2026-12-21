import CloverJIT.Resolver

namespace CloverJIT

variable {cls : RegisterClass} {ps : List (PendingAssignment cls)}

@[simp] theorem embed_inj {x y : ProgramLocation cls} :
    x.embed = y.embed ↔ x = y := by
  cases x <;> cases y <;> simp [ProgramLocation.embed]

@[simp] theorem embed_ne_scratch (x : ProgramLocation cls) (s : ScratchRegister cls) :
    x.embed ≠ .reg (.inr s) := by
  cases x <;> simp [ProgramLocation.embed]

structure ValidPending (ps : List (PendingAssignment cls)) : Prop where
  unique : (ps.map PendingAssignment.dst).Nodup
  noIdentity : ∀ a ∈ ps, a.src ≠ a.dst.embed
  noTemporary : ∀ a ∈ ps, a.src ≠ .reg (.inr .temporary)
  readiness : ∀ a ∈ ps, a.ready = true ↔ ∀ b ∈ ps, b.src ≠ a.dst.embed

theorem initializePending_valid (t : NormalizedTransfer cls) :
    ValidPending (initializePending t) := by
  constructor
  · simpa [initializePending, Function.comp_def] using t.val.unique
  · simp only [initializePending, List.forall_mem_map, ne_eq, embed_inj]
    exact fun a ha => Ne.symm (t.property a ha)
  · simp [initializePending]
  · simp [initializePending, List.any_eq_false]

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

/-- The substitution as a function on one surviving source. -/
def redirected (a : PendingAssignment cls) (src : AnyLocation cls) : AnyLocation cls :=
  match a.substitution with
  | none => src
  | some sub => sub.apply src

theorem redirected_blocked (blocked : a.ready = false) (src : AnyLocation cls) :
    redirected a src = if src = a.dst.embed then .reg (.inr .saved) else src := by
  simp [redirected, PendingAssignment.substitution, blocked, Substitution.apply]

theorem redirected_ready (ready : a.ready = true) (src : AnyLocation cls) :
    redirected a src = src ∨ (src = a.src ∧ redirected a src = a.dst.embed) := by
  rcases a with ⟨dst, s, r⟩
  change r = true at ready
  subst r
  cases dst <;> cases s <;>
    simp [redirected, PendingAssignment.substitution, Substitution.apply,
      ProgramLocation.embed]
  rename_i slot
  by_cases eq : src = .stack slot <;> simp [eq]

theorem redirected_cases (a : PendingAssignment cls) (src : AnyLocation cls) :
    redirected a src = src ∨
    (src = a.src ∧ redirected a src = a.dst.embed) ∨
    (src = a.dst.embed ∧ redirected a src = .reg (.inr .saved)) := by
  cases h : a.ready with
  | true => exact (redirected_ready h src).imp_right Or.inl
  | false => rw [redirected_blocked h]; split <;> simp_all

def survivors (a : PendingAssignment cls) (rest : List (PendingAssignment cls)) :=
  redirect rest a.substitution

def remaining (a : PendingAssignment cls) (rest : List (PendingAssignment cls)) :=
  updateReady (survivors a rest) a.src

theorem survivors_eq (a : PendingAssignment cls) (rest : List (PendingAssignment cls)) :
    survivors a rest = rest.map fun b => { b with src := redirected a b.src } := by
  cases hs : a.substitution <;> simp [survivors, redirect, redirected, hs]

theorem remaining_eq (a : PendingAssignment cls) (rest : List (PendingAssignment cls)) :
    remaining a rest = rest.map fun b =>
      { b with src := redirected a b.src,
               ready := b.ready || (b.dst.embed == a.src &&
                 !(survivors a rest).any (fun c => c.src == a.src)) } := by
  unfold remaining updateReady
  cases h : (survivors a rest).any (fun c => c.src == a.src) <;>
    simp [survivors_eq, Function.comp_def]

theorem remaining_dsts (a : PendingAssignment cls) (rest : List (PendingAssignment cls)) :
    (remaining a rest).map PendingAssignment.dst = rest.map PendingAssignment.dst := by
  simp [remaining_eq, Function.comp_def]

theorem surviving_dst (v : ValidPending (a :: rest)) {b : PendingAssignment cls}
    (hb : b ∈ rest) : a.dst.embed ≠ b.dst.embed := by
  have absent := (List.nodup_cons.mp v.unique).1
  exact fun eq => absent (List.mem_map.mpr ⟨b, hb, (embed_inj.mp eq).symm⟩)

/-- A surviving destination other than the consumed source is unread
    after the step exactly when it was unread before. -/
theorem readers_unchanged (v : ValidPending (a :: rest)) {b : PendingAssignment cls}
    (hb : b ∈ rest) (other : a.src ≠ b.dst.embed) :
    (∀ c ∈ a :: rest, c.src ≠ b.dst.embed) ↔
      ∀ c ∈ rest, redirected a c.src ≠ b.dst.embed := by
  have ne := surviving_dst v hb
  have scratch := (embed_ne_scratch b.dst .saved).symm
  rw [List.forall_mem_cons, and_iff_right other]
  apply forall_congr'
  intro c
  apply forall_congr'
  intro _
  rcases redirected_cases a c.src with eq | ⟨src, eq⟩ | ⟨src, eq⟩
  · rw [eq]
  · rw [eq, src]; exact iff_of_true other ne
  · rw [eq, src]; exact iff_of_true ne scratch

theorem redirected_noTemporary (a : PendingAssignment cls) {src : AnyLocation cls}
    (safe : src ≠ .reg (.inr .temporary)) :
    redirected a src ≠ .reg (.inr .temporary) := by
  rcases redirected_cases a src with eq | ⟨_, eq⟩ | ⟨_, eq⟩
  · rw [eq]; exact safe
  · rw [eq]; exact embed_ne_scratch _ _
  · simp [eq]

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
