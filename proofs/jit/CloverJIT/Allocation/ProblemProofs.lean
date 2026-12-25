import CloverJIT.Allocation.Problem

namespace CloverJIT.Allocation

theorem early_le (p : Position) : early p ≤ p := Nat.sub_le ..

theorem lt_next (p : Position) : p < next p := by
  unfold next early
  simp only [Position] at *; omega

theorem early_next (p : Position) : early (next p) = next p := by
  unfold next early
  simp only [Position] at *; omega

variable {T : Target} {ty : T.AllocationType} {a : AllocationTarget T}

theorem Occurrence.minimumCoverage_cases (o : Occurrence T ty) :
    o.minimumCoverage =
      match o.kind, o.position % 2 with
      | .use, 0 => ⟨early o.position, late o.position⟩
      | .use, _ => ⟨early o.position, next o.position⟩
      | .defn, 0 => ⟨early o.position, next o.position⟩
      | .defn, _ => ⟨late o.position, next o.position⟩ := by
  have parity : o.position % 2 = 0 ∨ o.position % 2 = 1 := by
    simp only [Position]; omega
  cases h : o.kind <;> rcases parity with p | p <;>
    simp [minimumCoverage, h, p, late, next, early] <;>
    simp only [Position] at * <;> omega

theorem Occurrence.minimumCoverage_contains (o : Occurrence T ty) :
    o.minimumCoverage.contains o.position := by
  cases h : o.kind <;> simp [Interval.contains, minimumCoverage, h, early_le, lt_next]

theorem Occurrence.minimumCoverage_nonempty (o : Occurrence T ty) :
    0 < o.minimumCoverage.length := by
  have ⟨h, k⟩ := o.minimumCoverage_contains
  unfold Interval.length
  simp only [Position] at *; omega

theorem Occurrence.minimumCoverage_inside (o : Occurrence T ty) :
    Interval.covers ⟨early o.position, next o.position⟩ o.minimumCoverage := by
  cases h : o.kind <;> simp [Interval.covers, minimumCoverage, h, early_le]
  exact lt_next _

theorem Occurrence.overlap_same_instruction {u : T.AllocationType}
    (x : Occurrence T ty) (y : Occurrence T u)
    (h : x.minimumCoverage.overlaps y.minimumCoverage) :
    early x.position = early y.position := by
  have hx := x.minimumCoverage_inside
  have hy := y.minimumCoverage_inside
  simp only [Interval.covers, Interval.overlaps, next, early] at hx hy h ⊢
  simp only [Position] at *; omega

theorem WellFormedRange.decompose {r : LiveRange T} (h : WellFormedRange a r) :
    ∃ d uses, r.occurrences = d :: uses ∧ ValidGroup a d uses := by
  unfold WellFormedRange at h
  cases e : r.occurrences with
  | nil => simp [e] at h
  | cons d uses => exact ⟨d, uses, rfl, by simpa [e] using h⟩

theorem WellFormedRange.supplyingDefinition {r : LiveRange T} (h : WellFormedRange a r)
    {u : Occurrence T r.allocationType} (hu : u ∈ r.occurrences) (k : u.kind = .use) :
    ∃ d, r.occurrences.head? = some d ∧ d.kind = .defn ∧ next d.position ≤ early u.position := by
  obtain ⟨d, uses, e, hd, _, _, hs, _⟩ := h.decompose
  rw [e] at hu ⊢
  refine ⟨d, rfl, hd, ?_⟩
  rcases List.mem_cons.mp hu with rfl | hmem
  · simp [hd] at k
  · exact (hs u hmem).2.2

/-- A single interval spans all occurrences, including positions with no read. -/
theorem WellFormedRange.coverage {r : LiveRange T} (h : WellFormedRange a r) :
    ∃ i, r.coverage = some i ∧ 0 < i.length ∧
      ∀ o ∈ r.occurrences, i.covers o.minimumCoverage := by
  obtain ⟨d, uses, e, hd, _, _, hs, sorted⟩ := h.decompose
  unfold LiveRange.coverage
  rw [e]
  cases last : uses.getLast? with
  | none =>
    have hempty : uses = [] := by simpa using last
    subst uses
    exact ⟨d.minimumCoverage, rfl, d.minimumCoverage_nonempty, by simp [Interval.covers]⟩
  | some v =>
    obtain ⟨xs, hx⟩ := List.getLast?_eq_some_iff.mp last
    subst uses
    have ⟨hv, _, after⟩ := hs v (by simp)
    refine ⟨⟨d.minimumCoverage.start, v.minimumCoverage.stop⟩, ?_, ?_, ?_⟩
    · simp [last]
    · simp [Interval.length, Occurrence.minimumCoverage, hd, hv]
      simp only [next, early, Position] at *
      omega
    intro o ho
    rcases List.mem_cons.mp ho with rfl | hm
    · simp [Interval.covers, Occurrence.minimumCoverage, hd, hv]
      exact Nat.le_trans after (Nat.le_trans (early_le _) (Nat.le_succ _))
    have ⟨hk, _, hp⟩ := hs o hm
    have le : o.position ≤ v.position := by
      rcases List.mem_append.mp hm with hin | hin
      · exact sorted.rel_of_mem_append hin (by simp)
      · simp at hin
        exact hin ▸ Nat.le_refl _
    simp [Interval.covers, Occurrence.minimumCoverage, hd, hv, hk, le]
    exact Nat.le_trans (Nat.le_of_lt (lt_next _)) hp

private theorem index_lt_next {slot : SpillSlotId} {used : List SpillSlotId}
    (h : slot ∈ used) : slot.index < nextSlotIndex used := by
  induction used with
  | nil => simp at h
  | cons s rest ih =>
    rw [nextSlotIndex]
    rcases List.mem_cons.mp h with rfl | hm
    · exact Nat.le_max_left ..
    · exact Nat.le_trans (ih hm) (Nat.le_max_right ..)

theorem freshSlot_not_mem (T : Target)
    (t : T.AllocationType) (used : List SpillSlotId) :
    freshSlot T t used ∉ used := by
  intro h
  have mem : freshSlot T t used ∈ used.filter (fun id => id.size == T.width t) :=
    List.mem_filter.mpr ⟨h, Nat.beq_refl _⟩
  exact Nat.lt_irrefl _ (index_lt_next mem)

end CloverJIT.Allocation
