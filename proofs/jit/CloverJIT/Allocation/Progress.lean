import CloverJIT.Allocation.Ownership
import CloverJIT.Allocation.ReferenceStrategyProofs

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {scratch : Scratch T}
  {scan : LiveRangeScan T} {bs : Array (Bundle T)} {s : Assignment bs}
  {sl : SliceId bs.size} {w : Weight T}

private def fixedDemand (e : Entry T) : Option (FixedDemand T) :=
  match e.2.requirement with
  | .fixedLocation loc => some ⟨e.2.minimumCoverage, loc.storage⟩
  | _ => none

private theorem fixed_entries (scan : LiveRangeScan T) :
    scan.fixedDemands = (scan.liveRanges.flatMap LiveRange.entries).filterMap fixedDemand := by
  rw [List.filterMap_flatMap]
  simp only [LiveRangeScan.fixedDemands, LiveRange.entries, List.filterMap_map]
  congr 1
  funext r
  congr 1
  funext o
  simp only [Function.comp_apply, fixedDemand]
  cases o.requirement <;> rfl

/-- Distinguish the scanned occurrences before projecting away their anchors.
    Equal demands at different positions in the list still have to be compatible. -/
theorem Feasible.fixed_compatible (laws : TargetLaws a scratch) (feasible : Feasible a scan)
    {t u : T.AllocationType} {o : Occurrence T t} {v : Occurrence T u}
    {l : ProgramLocation T t} {r : ProgramLocation T u}
    (left : (⟨t, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries)
    (right : (⟨u, v⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries)
    (distinct : o.anchor ≠ v.anchor)
    (ol : o.requirement = .fixedLocation l) (vr : v.requirement = .fixedLocation r)
    (overlap : o.minimumCoverage.overlaps v.minimumCoverage) :
    ¬ a.interferes (.program l.storage) (.program r.storage) := by
  have pairs := feasible.1
  rw [fixed_entries, List.pairwise_filterMap, List.pairwise_iff_getElem] at pairs
  obtain ⟨i, hi, ei⟩ := List.getElem_of_mem left
  obtain ⟨j, hj, ej⟩ := List.getElem_of_mem right
  have li : fixedDemand (T := T) ⟨t, o⟩ = some ⟨o.minimumCoverage, l.storage⟩ := by
    simp [fixedDemand, ol]
  have rj : fixedDemand (T := T) ⟨u, v⟩ = some ⟨v.minimumCoverage, r.storage⟩ := by
    simp [fixedDemand, vr]
  rcases Nat.lt_trichotomy i j with h | h | h
  · have f := pairs i j hi hj h
    rw [ei, ej] at f
    exact f _ li _ rj overlap
  · subst j
    exact False.elim (distinct (congrArg (fun e : Entry T => e.2.anchor) (ei.symm.trans ej)))
  · have f := pairs j i hj hi h
    rw [ei, ej] at f
    have rev : v.minimumCoverage.overlaps o.minimumCoverage := by
      simpa only [Interval.overlaps, Nat.max_comm, Nat.min_comm] using overlap
    exact fun hit => f _ rj _ li rev (laws.symm _ _ hit)

namespace Assignment

variable {j : Fin bs.size} {e : SliceEntry T bs[j].allocationType}

/-- A positive rank identifies a single mandatory occurrence even when
    the blocker has already been placed. -/
theorem Valid.positive_rank (valid : s.Valid a) (mem : e ∈ s.entries j)
    (pos : 0 < e.1.rank bs[j].occurrences e.2) :
    ∃ o, e.1.selected bs[j].occurrences = [o] ∧
      e.1.coverage bs[j].occurrences e.2 = [o.minimumCoverage] ∧
      e.1.rank bs[j].occurrences e.2 = o.rank := by
  have hx : e.1 ∈ s.slices j := by
    rw [← SliceEntry.fst_entries (s.slices j)]
    exact List.mem_map_of_mem mem
  have le := ((valid.1 j).2.2.2.1 _ hx).1
  unfold Slice.rank at pos
  split at pos
  · contradiction
  rename_i no
  simp only [Bool.or_eq_true, beq_iff_eq, not_or] at no
  exact (valid.1 j).mandatory_rank mem (Nat.lt_of_le_of_ne le no.2)
    (Bool.eq_false_iff.mpr no.1)

/-- The same anchor cannot be pending here and assigned in another slice. -/
theorem Partitioned.pending_ne_assigned (h : s.Partitioned) (packed : PackingCorrect a scan bs)
    {anchor other : OccurrenceAnchor} (pending : s.Unassigned sl) (owns : s.Owns sl anchor)
    {x : Slice T bs[j].allocationType} (mem : x ∈ s.slices j) (placed : x.location.isSome)
    (has : other ∈ (x.selected bs[j].occurrences).map (·.anchor)) :
    anchor ≠ other := by
  rintro rfl
  obtain ⟨n, hn, eq⟩ := List.getElem_of_mem mem
  have get : (s.slices j)[n]? = some x := List.getElem?_eq_some_iff.mpr ⟨hn, eq⟩
  have same := h.owner_eq packed owns (other := ⟨j, n⟩) ⟨x, get, has⟩
  subst sl
  simp [Unassigned, get, Option.isSome_iff_ne_none.mp placed] at pending

private theorem fixed_of_high_rank {t : T.AllocationType} {o : Occurrence T t}
    (high : 3 ≤ o.rank) : ∃ l, o.requirement = .fixedLocation l := by
  unfold Occurrence.rank at high
  cases req : o.requirement <;> simp only [req] at high
  · contradiction
  · split at high <;> contradiction
  · exact ⟨_, rfl⟩

/-- A rank-three conflict would witness two distinct incompatible fixed
    demands. Registers and fixed stack cells use the same storage test. -/
theorem permits_fixed (laws : TargetLaws a scratch) (packed : PackingCorrect a scan bs)
    (feasible : Feasible a scan) (valid : s.Valid a) (pending : s.Unassigned sl)
    {o : Occurrence T bs[sl.bundle].allocationType}
    {l : ProgramLocation T bs[sl.bundle].allocationType}
    (owns : s.Owns sl o.anchor)
    (scanned : (⟨_, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries)
    (req : o.requirement = .fixedLocation l) (w : Weight T) :
    s.permits a w ⟨_, .physical l, [o.minimumCoverage]⟩ ⟨3, 0⟩ := by
  refine (Bool.and_eq_true _ _).mpr ⟨rfl, ?_⟩
  apply List.all_eq_true.mpr
  intro k _
  apply List.all_eq_true.mpr
  intro z hz
  let os := bs[k].occurrences
  let inc : Occupant T := ⟨_, .physical l, [o.minimumCoverage]⟩
  by_cases hit : z.victim a inc os
  · by_cases low : z.1.rank os z.2 < 3
    · rw [Bool.or_eq_true]
      exact .inr (decide_eq_true (Or.inl low))
    have high := Nat.le_of_not_lt low
    obtain ⟨v, xs, cov, rank⟩ := valid.positive_rank hz (Nat.lt_of_lt_of_le (by decide : 0 < 3) high)
    obtain ⟨r, vr⟩ := fixed_of_high_rank (rank ▸ high)
    have mem : z.1 ∈ s.slices k := by
      rw [← SliceEntry.fst_entries (s.slices k)]
      exact List.mem_map_of_mem hz
    have has : v ∈ z.1.selected bs[k].occurrences := by rw [xs]; exact List.mem_cons_self
    have scanned' := valid.1.mem_scan packed mem has
    unfold SliceEntry.victim SliceEntry.occupant at hit
    cases loc : z.1.location with
    | none => simp [loc] at hit
    | some y =>
      have ne := valid.1.pending_ne_assigned packed pending owns mem (by simp [loc])
        (List.mem_map_of_mem (f := fun u => u.anchor) has)
      have legal := valid.2.1 k _ mem y (by simp [loc])
      have accepts := (Bool.and_eq_true _ _).mp legal |>.2
      rw [xs] at accepts
      cases y with
      | spill => simp [vr, LocationRequirement.accepts] at accepts
      | physical dst =>
        simp [vr, LocationRequirement.accepts] at accepts
        simp only [Option.map_some, Option.any_some, loc, inc, os, SliceEntry.atLocation,
          Occupant.conflicts, Location.interferes, cov] at hit
        simp [← accepts] at hit
        exact False.elim (feasible.fixed_compatible laws scanned scanned' ne req vr hit.2 hit.1)
  · rw [Bool.or_eq_true]
    left
    change (!z.victim a inc os) = true
    simp [hit]

end Assignment
end CloverJIT.Allocation
