import CloverJIT.Allocation.Strategy
import CloverJIT.Allocation.PlaceProofs
import CloverJIT.Allocation.SplitProofs

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T} {w : Weight T}
  {s : Assignment bs} {sl : SliceId bs.size}

theorem eraseDups_nodup {K : Type} [DecidableEq K] (xs : List K) : xs.eraseDups.Nodup := by
  suffices ∀ n, xs.length ≤ n → xs.eraseDups.Nodup from this _ (Nat.le_refl _)
  intro n
  induction n generalizing xs with
  | zero => cases xs <;> simp
  | succ n ih =>
    cases xs with
    | nil => simp
    | cons x xs =>
      intro le
      rw [List.eraseDups_cons, List.nodup_cons]
      exact ⟨by simp, ih _ (Nat.le_trans (List.length_filter_le _ _) (Nat.le_of_succ_le_succ le))⟩

namespace Assignment

theorem unassigned_iff :
    s.Unassigned sl ↔ ∃ x, (s.slices sl.bundle)[sl.index]? = some x ∧ x.location = none := by
  unfold Unassigned
  cases (s.slices sl.bundle)[sl.index]? <;> simp

theorem unfinished_iff : s.Unfinished ↔ ∃ id, s.Unassigned id := by
  unfold Unfinished
  constructor
  · intro h
    obtain ⟨i, _, found⟩ := List.any_eq_true.mp h
    obtain ⟨x, hx, pending⟩ := List.any_eq_true.mp found
    obtain ⟨n, hn, eq⟩ := List.getElem_of_mem hx
    exact ⟨⟨i, n⟩, unassigned_iff.mpr
      ⟨x, List.getElem?_eq_some_iff.mpr ⟨hn, eq⟩, Option.isNone_iff_eq_none.mp pending⟩⟩
  · rintro ⟨id, pending⟩
    obtain ⟨x, get, no⟩ := unassigned_iff.mp pending
    exact List.any_eq_true.mpr ⟨_, List.mem_finRange id.bundle,
      List.any_eq_true.mpr ⟨x, List.mem_of_getElem? get, Option.isNone_iff_eq_none.mpr no⟩⟩

theorem complete_iff : s.Complete ↔ ∀ i, ∀ x ∈ s.slices i, x.location.isSome := by
  simp [Complete, Unfinished, List.any_eq_true, List.mem_finRange, Option.isSome_iff_ne_none]

/-- Exhausting preferred choices cannot certify failure. Every possible
    action on this particular slice has to fail. -/
theorem blocked_iff :
    (¬ Nonempty (PermittedStep a w s sl)) ↔ ∀ act, s.applyAction a w sl act = none := by
  constructor
  · intro blocked act
    cases h : s.applyAction a w sl act with
    | none => rfl
    | some t => exact False.elim (blocked ⟨⟨act, t, h⟩⟩)
  · rintro failed ⟨⟨act, t, h⟩⟩
    rw [failed] at h
    contradiction

theorem tryStep_failed_iff (act : Action T bs[sl.bundle].allocationType) :
    s.tryStep a w sl act = none ↔ s.applyAction a w sl act = none := by
  unfold tryStep
  split <;> simp_all

theorem tryStep_action {act : Action T bs[sl.bundle].allocationType}
    {step : PermittedStep a w s sl} (h : s.tryStep a w sl act = some step) :
    step.action = act := by
  unfold tryStep at h
  split at h
  · contradiction
  · obtain rfl := Option.some.inj h
    rfl

end Assignment

/-- Neither primitive can succeed at a missing or already assigned index. -/
theorem PermittedStep.unassigned (step : PermittedStep a w s sl) : s.Unassigned sl := by
  obtain ⟨action, t, produced⟩ := step
  rw [Assignment.unassigned_iff]
  cases action with
  | place loc =>
    change s.place a w sl.bundle sl.index loc = some t at produced
    obtain ⟨pre, e, post, len, eq, pending, _⟩ := Assignment.place_parts produced
    refine ⟨e.1, ?_, pending⟩
    unfold Assignment.entries at eq
    rw [← SliceEntry.fst_entries (s.slices sl.bundle), eq, ← len, List.getElem?_map]
    simp
  | split cut =>
    change s.split sl.bundle sl.index cut = some t at produced
    unfold Assignment.split at produced
    cases eq : (s.slices sl.bundle).drop sl.index with
    | nil => simp [eq] at produced
    | cons x post =>
      simp only [eq] at produced
      split at produced
      · rename_i legal
        exact ⟨x, by rw [← List.head?_drop, eq]; rfl, legal.unassigned⟩
      · contradiction

theorem PermittedStep.replay_record (step : PermittedStep a w s sl) :
    step.record.replay s a w = some step.successor := step.produced

theorem PermittedStep.preserves_valid {scratch : Scratch T} (laws : TargetLaws a scratch)
    (valid : s.Valid a) (step : PermittedStep a w s sl) : step.successor.Valid a := by
  obtain ⟨action, successor, produced⟩ := step
  cases action with
  | place loc =>
    exact Assignment.place_preserves_valid laws valid
      (loc := loc) (i := sl.bundle) (n := sl.index) (w := w) produced
  | split cut =>
    exact Assignment.split_preserves_valid valid
      (c := cut) (i := sl.bundle) (n := sl.index) produced

theorem Strategy.initial_valid (strategy : Strategy a w bs) :
    (Assignment.initial bs).Valid a :=
  Assignment.initial_valid strategy.wellFormed

end CloverJIT.Allocation
