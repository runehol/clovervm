import CloverJIT.Substitution

namespace CloverJIT

variable {T : Target} {scratch : Scratch T} {ps rest : List (PendingAssignment T)}
  {a : PendingAssignment T}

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
theorem ValidPending.cycles (v : ValidPending scratch ps) (stuck : ∀ a ∈ ps, a.ready = false) :
    (ps.map (fun a => a.src.storage scratch)).Perm (ps.map fun a => .program a.dst.storage) := by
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

theorem ValidPending.perm {qs : List (PendingAssignment T)} (v : ValidPending scratch ps)
    (p : ps.Perm qs) : ValidPending scratch qs := by
  constructor
  · exact (p.map _).nodup_iff.mp v.unique
  · exact fun a ha => v.noIdentity a (p.mem_iff.mpr ha)
  · intro a ha
    rw [v.readiness a (p.mem_iff.mpr ha)]
    simp only [p.mem_iff]
  · obtain ⟨σ, reads⟩ := v.readable
    exact ⟨σ, fun a ha => reads a (p.mem_iff.mpr ha)⟩

theorem ValidPending.saved_free (v : ValidPending scratch ps)
    (stuck : ∀ a ∈ ps, a.ready = false) (b : PendingAssignment T) (hb : b ∈ ps)
    (s : T.ScratchStorage) : b.src.storage scratch ≠ .scratch s := by
  intro eq
  have mem := (v.cycles stuck).mem_iff.mp (List.mem_map.mpr ⟨b, hb, eq⟩)
  simp at mem

theorem ValidPending.unique_sources (v : ValidPending scratch ps)
    (stuck : ∀ a ∈ ps, a.ready = false) :
    (ps.map (fun b => b.src.storage scratch)).Nodup := by
  apply (v.cycles stuck).nodup_iff.mpr
  simpa [List.Nodup, List.pairwise_map, Function.comp_def] using v.unique

/-- Even when the blocked assignment is a load, no survivor can reuse it. -/
theorem ValidPending.consumed (v : ValidPending scratch (a :: rest))
    (stuck : ∀ b ∈ a :: rest, b.ready = false) :
    ∀ b ∈ rest, b.src.storage scratch ≠ a.src.storage scratch := by
  intro b hb eq
  exact (List.nodup_cons.mp (v.unique_sources stuck)).1 (List.mem_map.mpr ⟨b, hb, eq⟩)

abbrev CycleSource (T : Target) := Σ ty : T.AllocationType, ProgramLocation T ty

private def readerAt (dst : T.ProgramStorage) (b : PendingAssignment T) : Option (CycleSource T) :=
  match b.src with
  | .saved => none
  | .program loc => if loc.storage = dst then some ⟨b.ty, loc⟩ else none

def findReader (ps : List (PendingAssignment T)) (dst : T.ProgramStorage) :
    Option (CycleSource T) :=
  ps.findSome? (readerAt dst)

theorem findReader_spec {d : T.ProgramStorage} {src : CycleSource T}
    (found : findReader ps d = some src) :
    src.2.storage = d ∧ ∃ b ∈ ps, b.ty = src.1 ∧ b.src.storage scratch = .program d := by
  obtain ⟨pre, b, post, split, hit, _⟩ := List.findSome?_eq_some_iff.mp found
  have mem : b ∈ ps := by rw [split]; simp
  unfold readerAt at hit
  cases eq : b.src with
  | saved => simp [eq] at hit
  | program loc =>
    simp only [eq] at hit
    split at hit
    next same =>
      cases hit
      exact ⟨same, b, mem, rfl, by rw [eq]; exact congrArg AnyStorage.program same⟩
    · contradiction

/-- A blocked writer has a surviving reader even before the counting argument.
    No identity assignment can be its own reader. -/
theorem ValidPending.findReader_some (v : ValidPending scratch (a :: rest))
    (blocked : a.ready = false) :
    ∃ src, findReader rest a.dst.storage = some src := by
  cases h : findReader rest a.dst.storage with
  | some src => exact ⟨src, rfl⟩
  | none =>
    have miss := List.findSome?_eq_none_iff.mp h
    have ready := (v.readiness a List.mem_cons_self).mpr (by
      intro b hb
      rcases List.mem_cons.mp hb with rfl | hb
      · exact v.noIdentity _ List.mem_cons_self
      · have no := miss b hb
        cases eq : b.src <;> simp [readerAt, eq, PendingSource.storage] at no ⊢
        exact no)
    simp [blocked] at ready

/-- The save reads the old value at the reader's type, which can differ
    from the type of the write about to overwrite it. -/
def CycleSource.save (src : CycleSource T) : InsertedCopy T :=
  match src.2 with
  | .reg r => .mov .saved (.program r)
  | .stack slot => .loadStack .saved slot

def CycleSource.substitution (src : CycleSource T) : Substitution T src.1 :=
  .save src.2

theorem CycleSource.save_phase (scratch : Scratch T) (src : CycleSource T) :
    (ofCopy scratch src.save).assignments =
      [⟨src.1, .scratch (scratch.saved src.1), .program src.2.storage⟩] := by
  obtain ⟨ty, loc⟩ := src
  cases loc <;> rfl

theorem CycleSource.fits {src : CycleSource T}
    (found : findReader rest a.dst.storage = some src) :
    src.substitution.Fits scratch a :=
  (findReader_spec (scratch := scratch) found).1

/-- Every read of the old destination becomes a read of the typed save. -/
theorem ValidPending.redirect_save (v : ValidPending scratch (a :: rest))
    {src : CycleSource T} (found : findReader rest a.dst.storage = some src)
    {b : PendingAssignment T} (hb : b ∈ rest) :
    (b.redirect src.substitution).src.storage scratch =
      if b.src.storage scratch = .program a.dst.storage then .scratch (scratch.saved src.1)
      else b.src.storage scratch := by
  obtain ⟨eq, c, hc, type, read⟩ := findReader_spec (scratch := scratch) found
  obtain ⟨_, readable⟩ := v.readable
  have same : src.substitution.source = a.dst.storage := eq
  rw [readable.readersAgree.redirect src.substitution (List.mem_cons_of_mem a hc) type
    (by rw [same, read]) (List.mem_cons_of_mem a hb), same]
  rfl

def PendingAssignment.emit (a : PendingAssignment T) : Copies T :=
  match a.dst, a.src with
  | .reg dst, .program (.reg src) => [.mov (.program dst) (.program src)]
  | .reg dst, .saved => [.mov (.program dst) .saved]
  | .reg dst, .program (.stack slot) => [.loadStack (.program dst) slot]
  | .stack dst, .program (.reg src) => [.storeStack dst (.program src)]
  | .stack dst, .saved => [.storeStack dst .saved]
  | .stack dst, .program (.stack src) =>
    [.loadStack .temporary src, .storeStack dst .temporary]

structure StepResult (T : Target) where
  copies : Copies T
  remaining : List (PendingAssignment T)

def breakCycle (a : PendingAssignment T) (rest : List (PendingAssignment T))
    (src : CycleSource T) : StepResult T :=
  ⟨src.save :: a.emit, remaining a rest (some src.substitution)⟩

end CloverJIT
