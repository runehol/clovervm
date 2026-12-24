import CloverJIT.Allocation.LegalCuts
import CloverJIT.Allocation.LegalPlacements

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {s : Assignment bs}
  {a : AllocationTarget T} {w : Weight T} {sl : SliceId bs.size}

private def pendingSlices (s : Assignment bs) : List (SliceId bs.size) :=
  (List.finRange bs.size).flatMap fun i =>
    (List.range (s.slices i).length).filterMap fun n =>
      if s.Unassigned ⟨i, n⟩ then some ⟨i, n⟩ else none

private theorem mem_pendingSlices : sl ∈ s.pendingSlices ↔ s.Unassigned sl := by
  obtain ⟨i, n⟩ := sl
  simp only [pendingSlices, List.mem_flatMap, List.mem_finRange, true_and,
    List.mem_filterMap, List.mem_range]
  constructor
  · rintro ⟨j, m, _, h⟩
    split at h
    · cases h
      assumption
    · contradiction
  · intro pending
    obtain ⟨x, hx, _⟩ := unassigned_iff.mp pending
    obtain ⟨lt, _⟩ := List.getElem?_eq_some_iff.mp hx
    exact ⟨i, n, lt, ite_eq_left pending⟩

private def splits (s : Assignment bs) (a : AllocationTarget T) (w : Weight T)
    (sl : SliceId bs.size) : List (PermittedStep a w s sl) :=
  match (s.slices sl.bundle).drop sl.index with
  | [] => []
  | x :: rest =>
    let out := x.outgoing (rest.head?.bind Slice.incoming)
    (x.legalCuts bs[sl.bundle].occurrences out).filterMap fun c =>
      s.tryStep a w sl (.split c)

/-- Every pending slice contributes placements followed by cuts. Keep the
    selected ID with its checked successor for replay and recursion. -/
def successors (s : Assignment bs) (a : AllocationTarget T) (w : Weight T) :
    List ((sl : SliceId bs.size) × PermittedStep a w s sl) :=
  s.pendingSlices.flatMap fun sl =>
    (s.legalPlacements a w sl ++ s.splits a w sl).map (Sigma.mk sl)

private theorem tryStep_self (step : PermittedStep a w s sl) :
    s.tryStep a w sl step.action = some step := by
  obtain ⟨act, t, h⟩ := step
  unfold tryStep
  split
  · rename_i failed
    cases failed.symm.trans h
  · rename_i ok
    cases Option.some.inj (ok.symm.trans h)
    rfl

private theorem mem_splits {step : PermittedStep a w s sl} :
    step ∈ s.splits a w sl ↔ ∃ c, step.action = .split c := by
  have pending := step.unassigned
  unfold Unassigned at pending
  rw [← List.head?_drop] at pending
  unfold splits
  cases row : (s.slices sl.bundle).drop sl.index with
  | nil => simp [row] at pending
  | cons x rest =>
    rw [List.mem_filterMap]
    constructor
    · rintro ⟨c, _, hit⟩
      exact ⟨c, tryStep_action hit⟩
    · rintro ⟨c, eq⟩
      have hit := tryStep_self step
      rw [eq] at hit
      refine ⟨c, Slice.mem_legalCuts.mpr ?_, hit⟩
      apply Decidable.byContradiction
      intro illegal
      have failed := (ReferenceStrategy.split_failed (a := a) (w := w) row c).mpr illegal
      rw [hit] at failed
      contradiction

theorem mem_successors_iff {step : PermittedStep a w s sl} :
    ⟨sl, step⟩ ∈ s.successors a w ↔
      step ∈ s.legalPlacements a w sl ∨ ∃ c, step.action = .split c := by
  rw [successors, List.mem_flatMap, ← mem_splits, ← List.mem_append]
  constructor
  · rintro ⟨j, _, h⟩
    obtain ⟨other, mem, eq⟩ := List.mem_map.mp h
    cases eq
    exact mem
  · exact fun h => ⟨sl, mem_pendingSlices.mpr step.unassigned, List.mem_map_of_mem h⟩

theorem successors_sound {step : PermittedStep a w s sl}
    (mem : ⟨sl, step⟩ ∈ s.successors a w) :
    match step.action with
    | .place loc => s.CanonicalPlacement loc
    | .split _ => True := by
  rcases mem_successors_iff.mp mem with placed | ⟨c, eq⟩
  · obtain ⟨l, eq, canonical⟩ := legalPlacements_sound placed
    rw [eq]
    exact canonical
  · rw [eq]
    trivial

/-- Splits are exact by mem_successors_iff. Placements are exhaustive by
    storage identity under the canonical fresh-slot rule. -/
theorem successors_place_complete {scratch : Scratch T} (laws : TargetLaws a scratch)
    (wf : WellFormedBundle a bs[sl.bundle]) (step : PermittedStep a w s sl)
    {loc : Location T bs[sl.bundle].allocationType} (eq : step.action = .place loc)
    (canonical : s.CanonicalPlacement loc) :
    ∃ r : PermittedStep a w s sl, ⟨sl, r⟩ ∈ s.successors a w ∧
      r.action.placementKey = some loc.key := by
  have hit := tryStep_self step
  rw [eq] at hit
  obtain ⟨r, mem, key⟩ := legalPlacements_complete laws wf step.unassigned canonical
    (w := w) (by rw [hit]; simp)
  exact ⟨r, mem_successors_iff.mpr (.inl mem), key⟩

end CloverJIT.Allocation.Assignment
