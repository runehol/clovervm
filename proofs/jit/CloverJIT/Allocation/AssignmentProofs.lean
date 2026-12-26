import CloverJIT.Allocation.Assignment
import CloverJIT.Allocation.PackingProofs

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {b : Bundle T}

private theorem range_order {r : LiveRange T} (h : WellFormedRange a r) :
    (r.occurrences.map Occurrence.orderPosition).Pairwise (· ≤ ·) := by
  obtain ⟨d, uses, eq, hd, _, _, hs, sorted⟩ := h.decompose
  rw [List.pairwise_map, eq, List.pairwise_cons]
  constructor
  · intro u hu
    simpa [Occurrence.orderPosition, hd, (hs u hu).1] using (hs u hu).2.2
  · apply sorted.imp_of_mem
    intro x y hx hy hxy
    simp only [Occurrence.orderPosition, (hs x hx).1, (hs y hy).1, early, Position] at *
    omega

/-- The transfer bound of a definition is at the end of its minimum
    coverage. For a use it is at the start, even when read Late. -/
private theorem order_bounds {r : LiveRange T} (h : WellFormedRange a r)
    {o : Occurrence T r.allocationType} (ho : o ∈ r.occurrences) :
    (PackingBundle.interval r).start ≤ o.orderPosition ∧
      o.orderPosition ≤ (PackingBundle.interval r).stop := by
  obtain ⟨i, hi, _, covers⟩ := h.coverage
  have ⟨left, right⟩ := covers o ho
  have le : o.minimumCoverage.start ≤ o.minimumCoverage.stop :=
    Nat.le_of_lt (Nat.lt_of_sub_pos o.minimumCoverage_nonempty)
  simp only [PackingBundle.interval, hi, Option.getD_some]
  cases k : o.kind with
  | use =>
    have eq : o.orderPosition = o.minimumCoverage.start := by
      simp [Occurrence.orderPosition, Occurrence.minimumCoverage, k]
    rw [eq]
    exact ⟨left, Nat.le_trans le right⟩
  | defn =>
    have eq : o.orderPosition = o.minimumCoverage.stop := by
      simp [Occurrence.orderPosition, Occurrence.minimumCoverage, k]
    rw [eq]
    exact ⟨Nat.le_trans left le, right⟩

/-- Within each group use scanner ordering. Between groups the preceding
    range ends no later than the next range starts. -/
theorem WellFormedBundle.orderedPositions (h : WellFormedBundle a b) :
    (b.occurrences.map Occurrence.orderPosition).Pairwise (· ≤ ·) := by
  obtain ⟨p, valid, entries, _⟩ := h
  have eq := congrArg (List.map (fun e : Entry T => e.snd.orderPosition)) entries
  simp only [Bundle.entries, LiveRange.entries, List.map_flatMap, List.map_map,
    Function.comp_def] at eq
  rw [eq, List.pairwise_flatMap]
  refine ⟨fun r hr => range_order (valid.ranges r hr), ?_⟩
  apply valid.sorted.imp_of_mem
  intro x y hx hy before l hl r hr
  obtain ⟨u, hu, rfl⟩ := List.mem_map.mp hl
  obtain ⟨v, hv, rfl⟩ := List.mem_map.mp hr
  exact Nat.le_trans (order_bounds (valid.ranges x hx) hu).2
    (Nat.le_trans before (order_bounds (valid.ranges y hy) hv).1)

theorem Slice.whole_valid (h : WellFormedBundle a b) :
    ValidPartition b [Slice.whole b] := by
  refine ⟨rfl, rfl, rfl, ?_, ?_, ?_⟩
  · intro s hs
    obtain rfl := List.mem_singleton.mp hs
    exact ⟨Nat.zero_le _, fun _ hp => nomatch hp⟩
  · intro pair hp
    obtain rfl := List.mem_singleton.mp hp
    obtain ⟨d, tail, eq, hd⟩ := h.leadingDefinition
    simp only [Slice.whole, Slice.endpoints, eq, List.length_cons, Nat.zero_ne_add_one,
      ite_false, List.getElem?_cons_zero, hd]
    rfl
  · simpa only [List.flatMap_singleton, Slice.positions, Slice.selected, Slice.whole,
      Option.toList_none, List.nil_append, List.drop_zero, Nat.sub_zero, List.take_length]
      using h.orderedPositions

/-- Adjacency excludes equality, so even an empty slice transfers only
    between strictly ordered points. -/
theorem ValidPartition.strictEndpoints {pre rest : List (Slice T b.allocationType)}
    {s t : Slice T b.allocationType} {p q : Position}
    (h : ValidPartition b (pre ++ s :: t :: rest))
    (hin : s.incoming = some p) (hout : s.outgoing t.incoming = some q) : p < q := by
  unfold Slice.outgoing at hout
  split at hout
  · contradiction
  rename_i ne
  have diff : p ≠ q := by
    intro eq
    exact ne (by rw [hin, hout, eq])
  obtain ⟨_, _, _, _, _, sorted⟩ := h
  rw [List.flatMap_append] at sorted
  have tail := (List.pairwise_append.mp sorted).2.1
  simp only [List.flatMap_cons] at tail
  have le : p ≤ q := tail.rel_of_mem_append
    (by simp [Slice.positions, hin]) (by simp [Slice.positions, hout])
  exact Nat.lt_of_le_of_ne le diff

variable {bundles : Array (Bundle T)}

theorem Assignment.initial_partitioned (wf : ∀ b ∈ bundles, WellFormedBundle a b) :
    (initial bundles).Partitioned :=
  fun i => Slice.whole_valid (wf bundles[i] (Array.getElem_mem i.isLt))

theorem Assignment.initial_unassigned (bundles : Array (Bundle T)) :
    (initial bundles).AllUnassigned := by
  intro i sl h
  simp [initial] at h
  rw [h]
  rfl

end CloverJIT.Allocation
