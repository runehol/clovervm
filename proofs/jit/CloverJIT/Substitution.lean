import CloverJIT.Pending

namespace CloverJIT

inductive Substitution (T : Target) (ty : T.AllocationType) where
  | save (src : ProgramLocation T ty)
  | reuseLoad (slot : T.StackAccess ty) (dst : T.ProgramRegisterAccess ty)

variable {T : Target} {ty u : T.AllocationType} {scratch : Scratch T}
  {ps rest : List (PendingAssignment T)} {a b : PendingAssignment T}

def Substitution.source : Substitution T ty → T.ProgramStorage
  | .save loc => loc.storage
  | .reuseLoad slot _ => T.stackStorage slot

def Substitution.replacement : Substitution T ty → PendingSource T ty
  | .save _ => .saved
  | .reuseLoad _ dst => .program (.reg dst)

def PendingSource.reads (src : PendingSource T ty) (d : T.ProgramStorage) : Bool :=
  match src with
  | .saved => false
  | .program loc => decide (loc.storage = d)

theorem PendingSource.reads_iff (scratch : Scratch T) (src : PendingSource T ty)
    (d : T.ProgramStorage) :
    src.reads d = true ↔ src.storage scratch = .program d := by
  cases src <;> simp [reads, storage]

def Substitution.apply (sub : Substitution T ty) (src : PendingSource T ty) :
    PendingSource T ty :=
  if src.reads sub.source then sub.replacement else src

def PendingAssignment.redirect (a : PendingAssignment T) (sub : Substitution T ty) :
    PendingAssignment T :=
  if h : ty = a.ty then { a with src := (h ▸ sub : Substitution T a.ty).apply a.src }
  else a

theorem PendingAssignment.redirect_src (scratch : Scratch T) (b : PendingAssignment T)
    (sub : Substitution T ty) :
    (b.redirect sub).src.storage scratch =
      if ty = b.ty ∧ b.src.storage scratch = .program sub.source then
        sub.replacement.storage scratch else b.src.storage scratch := by
  by_cases eq : ty = b.ty
  · subst ty
    rw [redirect, dite_eq_left rfl]
    simp only [Substitution.apply, PendingSource.reads_iff scratch,
      true_and]
    split <;> rfl
  · rw [redirect, dite_eq_right eq]
    simp [eq]

/-- A substitution taken from an actual reader reaches every alias of its
    source, even when the access metadata differs. -/
theorem ReadersAgree.redirect (agree : ReadersAgree scratch ps)
    (sub : Substitution T ty) (ha : a ∈ ps) (type : a.ty = ty)
    (source : a.src.storage scratch = .program sub.source) (hb : b ∈ ps) :
    (b.redirect sub).src.storage scratch =
      if b.src.storage scratch = .program sub.source then sub.replacement.storage scratch
      else b.src.storage scratch := by
  rw [PendingAssignment.redirect_src]
  by_cases hit : b.src.storage scratch = .program sub.source
  · have eq := (agree b hb a ha (hit.trans source.symm)).trans type
    simp [hit, eq]
  · simp [hit]

def redirect (ps : List (PendingAssignment T)) (sub : Option (Substitution T ty)) :
    List (PendingAssignment T) :=
  match sub with
  | none => ps
  | some r => ps.map fun b => b.redirect r

/-- Redirect first. A consumed save has no program writer to release. -/
def updateReady (ps : List (PendingAssignment T)) (src : PendingSource T u) :
    List (PendingAssignment T) :=
  match src with
  | .saved => ps
  | .program loc =>
      if ps.any (fun a => a.src.reads loc.storage) then ps
      else ps.map fun a => { a with ready := a.ready || decide (loc.storage = a.dst.storage) }

def remaining (a : PendingAssignment T) (rest : List (PendingAssignment T))
    (sub : Option (Substitution T ty)) : List (PendingAssignment T) :=
  updateReady (redirect rest sub) a.src

variable {sub : Option (Substitution T ty)}

/-- Only the consumed source or the removed destination may lose readers.
    A replacement is either saved or in the completed destination. -/
def Substitution.Fits (scratch : Scratch T) (a : PendingAssignment T) :
    Substitution T ty → Prop
  | .save src => src.storage = a.dst.storage
  | .reuseLoad slot dst =>
      .program (T.stackStorage slot) = a.src.storage scratch ∧
      T.registerStorage dst = a.dst.storage

def redirected (sub : Option (Substitution T ty)) (b : PendingAssignment T) :=
  match sub with
  | none => b
  | some r => b.redirect r

private theorem redirect_eq (ps : List (PendingAssignment T)) (sub : Option (Substitution T ty)) :
    redirect ps sub = ps.map (redirected sub) := by
  cases sub with
  | none => exact (List.map_id _).symm
  | some _ => rfl

private theorem redirected_fields (sub : Option (Substitution T ty)) (b : PendingAssignment T) :
    (redirected sub b).ty = b.ty ∧ (redirected sub b).dst.storage = b.dst.storage ∧
      (redirected sub b).ready = b.ready := by
  cases sub with
  | none => exact ⟨rfl, rfl, rfl⟩
  | some r =>
    rw [redirected, PendingAssignment.redirect]
    by_cases h : ty = b.ty
    · rw [dite_eq_left h]; exact ⟨rfl, rfl, rfl⟩
    · rw [dite_eq_right h]; exact ⟨rfl, rfl, rfl⟩

theorem redirected_type (sub : Option (Substitution T ty)) (b : PendingAssignment T) :
    (redirected sub b).ty = b.ty := (redirected_fields sub b).1

theorem redirected_dst (sub : Option (Substitution T ty)) (b : PendingAssignment T) :
    (redirected sub b).dst.storage = b.dst.storage := (redirected_fields sub b).2.1

@[simp] private theorem redirected_ready (sub : Option (Substitution T ty)) (b : PendingAssignment T) :
    (redirected sub b).ready = b.ready := (redirected_fields sub b).2.2

private theorem readers_unchanged (fits : ∀ r ∈ sub, r.Fits scratch a)
    (d : T.ProgramStorage) (ne : a.dst.storage ≠ d) (other : a.src.storage scratch ≠ .program d)
    (c : PendingAssignment T) :
    (redirected sub c).src.storage scratch ≠ .program d ↔
      c.src.storage scratch ≠ .program d := by
  cases sub with
  | none => rfl
  | some r =>
    have fit := fits r rfl
    rw [redirected, PendingAssignment.redirect_src]
    split
    next hit =>
      rw [hit.2]
      cases r with
      | save loc =>
        simp [Substitution.source, Substitution.replacement, PendingSource.storage,
          show loc.storage = a.dst.storage from fit, ne]
      | reuseLoad slot dst =>
        simp only [Substitution.Fits] at fit
        simp only [Substitution.source, Substitution.replacement, PendingSource.storage,
          ProgramLocation.storage, fit.1, fit.2]
        exact iff_of_true (fun eq => ne (AnyStorage.program.inj eq)) other
    · rfl

private theorem updateReady_eq (scratch : Scratch T) (ps : List (PendingAssignment T))
    (src : PendingSource T u) :
    updateReady ps src = ps.map fun b =>
      { b with ready := b.ready || (decide (src.storage scratch = .program b.dst.storage) &&
        !ps.any (fun c => decide (c.src.storage scratch = src.storage scratch))) } := by
  cases src with
  | saved => simp [updateReady, PendingSource.storage]
  | program loc =>
    have reads : ∀ c : PendingAssignment T, c.src.reads loc.storage =
        decide (c.src.storage scratch = .program loc.storage) := by
      intro c
      cases c.src <;> simp [PendingSource.reads, PendingSource.storage]
    have locEq : PendingSource.storage scratch (.program loc) = .program loc.storage := rfl
    simp only [updateReady, locEq, reads]
    cases h : ps.any (fun c => decide (c.src.storage scratch = .program loc.storage)) <;> simp

theorem remaining_eq (scratch : Scratch T) (a : PendingAssignment T)
    (rest : List (PendingAssignment T)) (sub : Option (Substitution T ty)) :
    remaining a rest sub = rest.map fun b =>
      { redirected sub b with ready := b.ready ||
        (decide (a.src.storage scratch = .program b.dst.storage) &&
          !rest.any (fun c => decide ((redirected sub c).src.storage scratch =
            a.src.storage scratch))) } := by
  simp [remaining, updateReady_eq scratch, redirect_eq, redirected_dst, Function.comp_def]

theorem remaining_dsts (a : PendingAssignment T) (rest : List (PendingAssignment T))
    (sub : Option (Substitution T ty)) :
    (remaining a rest sub).map (·.dst.storage) = rest.map (·.dst.storage) := by
  unfold remaining updateReady
  split
  · simp [redirect_eq, redirected_dst, Function.comp_def]
  · split <;> simp [redirect_eq, redirected_dst, Function.comp_def]

theorem remaining_unique (v : ValidPending scratch (a :: rest)) (sub : Option (Substitution T ty)) :
    ((remaining a rest sub).map (·.dst.storage)).Nodup := by
  rw [remaining_dsts]
  exact (List.nodup_cons.mp v.unique).2

/-- The cached flags agree with a fresh scan after any fitting redirection. -/
theorem remaining_readiness (v : ValidPending scratch (a :: rest))
    (fits : ∀ r ∈ sub, r.Fits scratch a) :
    ∀ b ∈ remaining a rest sub, b.ready = true ↔
      ∀ c ∈ remaining a rest sub, c.src.storage scratch ≠ .program b.dst.storage := by
  rw [remaining_eq scratch]
  simp only [List.forall_mem_map, redirected_dst, Bool.or_eq_true, Bool.and_eq_true,
    decide_eq_true_eq, Bool.not_eq_true', List.any_eq_false]
  intro b hb
  rw [v.readiness b (List.mem_cons_of_mem _ hb), List.forall_mem_cons]
  by_cases same : a.src.storage scratch = .program b.dst.storage
  · simp [same]
  · have ne : a.dst.storage ≠ b.dst.storage :=
      fun eq => (List.nodup_cons.mp v.unique).1 (List.mem_map.mpr ⟨b, hb, eq.symm⟩)
    simp [same, readers_unchanged fits _ ne same]

theorem remaining_noIdentity (v : ValidPending scratch (a :: rest))
    (fits : ∀ r ∈ sub, r.Fits scratch a) :
    ∀ b ∈ remaining a rest sub, b.src.storage scratch ≠ .program b.dst.storage := by
  rw [remaining_eq scratch]
  simp only [List.forall_mem_map, redirected_dst]
  intro b hb
  have old := v.noIdentity b (List.mem_cons_of_mem _ hb)
  have ne : a.dst.storage ≠ b.dst.storage :=
    fun eq => (List.nodup_cons.mp v.unique).1 (List.mem_map.mpr ⟨b, hb, eq.symm⟩)
  cases sub with
  | none => exact old
  | some r =>
    rw [redirected, PendingAssignment.redirect_src]
    split
    · have fit := fits r rfl
      cases r with
      | save => simp [Substitution.replacement, PendingSource.storage]
      | reuseLoad slot dst =>
        simp only [Substitution.Fits] at fit
        exact fun eq => ne (fit.2.symm.trans (AnyStorage.program.inj eq))
    · exact old

end CloverJIT
