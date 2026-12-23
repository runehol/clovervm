import CloverJIT.Allocation.Feasibility
import CloverJIT.Allocation.ProblemProofs

namespace CloverJIT.Allocation

-- Remove the matched element by its position. This avoids the classical
-- equality decision in List.Nodup.length_le_of_subset.
private theorem count_subset {α : Type} {xs ys : List α}
    (h : xs.Nodup) (sub : xs ⊆ ys) : xs.length ≤ ys.length := by
  induction xs generalizing ys with
  | nil => exact Nat.zero_le _
  | cons x xs ih =>
    obtain ⟨left, right, rfl⟩ := List.append_of_mem (sub List.mem_cons_self)
    obtain ⟨fresh, tail⟩ := List.nodup_cons.mp h
    have smaller : xs ⊆ left ++ right := by
      intro y hy
      have mem := sub (List.mem_cons_of_mem x hy)
      have ne : y ≠ x := fun eq => fresh (eq ▸ hy)
      simpa [ne] using mem
    simpa [Nat.add_assoc, Nat.add_comm, Nat.add_left_comm] using
      Nat.succ_le_succ (ih tail smaller)

/-- Count the selected demand alongside the distinct demands charged to
    blockers. Even if several blockers name the same candidate, their
    first projections cannot exhaust the candidate list. -/
theorem exists_unblocked {α β : Type} [DecidableEq β]
    {demand : List α} {candidates : List β} {selected : α}
    (blockers : List (β × α))
    (hselected : selected ∈ demand)
    (hcapacity : demand.length ≤ candidates.length)
    (hcandidates : candidates.Nodup)
    (hdistinct : (blockers.map Prod.snd).Nodup)
    (hcounted : ∀ b ∈ blockers, b.2 ∈ demand)
    (hother : ∀ b ∈ blockers, b.2 ≠ selected) :
    ∃ r ∈ candidates, r ∉ blockers.map Prod.fst := by
  have distinct : (selected :: blockers.map Prod.snd).Nodup := by
    refine List.nodup_cons.mpr ⟨?_, hdistinct⟩
    intro h
    obtain ⟨b, hb, eq⟩ := List.mem_map.mp h
    exact hother b hb eq
  have counted : selected :: blockers.map Prod.snd ⊆ demand := by
    intro x hx
    rcases List.mem_cons.mp hx with rfl | hm
    · exact hselected
    obtain ⟨b, hb, rfl⟩ := List.mem_map.mp hm
    exact hcounted b hb
  have bound := count_subset distinct counted
  apply Decidable.byContradiction
  intro h
  have full : candidates ⊆ blockers.map Prod.fst := by
    intro r hr
    exact Decidable.byContradiction fun hn => h ⟨r, hr, hn⟩
  have exhausted := count_subset hcandidates full
  simp only [List.length_cons, List.length_map] at bound exhausted
  omega

variable {T : Target} {a : AllocationTarget T} {s : LiveRangeScan T}

theorem Occurrence.minimumCoverage_phase {ty : T.AllocationType} (o : Occurrence T ty) :
    o.minimumCoverage ∈ phases (early o.minimumCoverage.start) := by
  have eq : early o.minimumCoverage.start = early o.position := by
    cases k : o.kind <;> simp [Occurrence.minimumCoverage, k, early, Position] <;> omega
  have same : early (early o.position) = early o.position := by
    simp only [early, Position]; omega
  rw [eq, o.minimumCoverage_cases]
  simp only [phases, late, next, same]
  split
  · exact List.mem_cons_self
  · exact .tail _ (.tail _ (.head _))
  · exact .tail _ (.tail _ (.head _))
  · exact .tail _ (.head _)

theorem LiveRangeScan.registerDemand_phase {d : RegisterDemand T}
    (hd : d ∈ s.registerDemands) :
    d.interval ∈ phases (early d.interval.start) := by
  obtain ⟨r, _, hr⟩ := List.mem_flatMap.mp hd
  obtain ⟨o, _, h⟩ := List.mem_filterMap.mp hr
  split at h <;> simp at h
  subst d
  exact o.minimumCoverage_phase

theorem mem_demand {flex : List (RegisterDemand T)} {d : RegisterDemand T}
    {t : T.AllocationType} {m : Interval} (hd : d ∈ flex)
    (hc : a.registerClass d.ty = a.registerClass t) (hm : d.interval.covers m) :
    d.anchor ∈ demand a flex t m := by
  exact List.mem_map.mpr ⟨d, List.mem_filter.mpr ⟨hd, decide_eq_true ⟨hc, hm⟩⟩, rfl⟩

theorem Feasible.capacity (h : Feasible a s) {d : RegisterDemand T}
    (hd : d ∈ s.registerDemands) {m : Interval} (hm : m ∈ phases (early d.interval.start)) :
    CapacityAt a s.fixedDemands s.registerDemands d.ty m := by
  apply h.2 (d.ty, early d.interval.start) _ m hm
  exact List.mem_eraseDups.mpr (List.mem_map.mpr ⟨d, hd, rfl⟩)

theorem available_nodup {scratch : Scratch T} (laws : TargetLaws a scratch)
    (fixed : List (FixedDemand T)) (t : T.AllocationType) (m : Interval) :
    (available a fixed t m).Nodup :=
  List.filter_sublist.nodup (laws.distinct t)

/-- The assignment proof supplies the last three hypotheses by charging
    non-evictable occupants to their unique scanned occurrences. -/
theorem Feasible.exists_unblocked {scratch : Scratch T} (laws : TargetLaws a scratch)
    (h : Feasible a s) {d : RegisterDemand T} (hd : d ∈ s.registerDemands)
    (blockers : List (T.ProgramStorage × OccurrenceAnchor))
    (hdistinct : (blockers.map Prod.snd).Nodup)
    (hcounted : ∀ b ∈ blockers, b.2 ∈ demand a s.registerDemands d.ty d.interval)
    (hother : ∀ b ∈ blockers, b.2 ≠ d.anchor) :
    ∃ r ∈ available a s.fixedDemands d.ty d.interval, r ∉ blockers.map Prod.fst :=
  Allocation.exists_unblocked blockers
    (mem_demand hd rfl (by simp [Interval.covers]))
    (h.capacity hd (LiveRangeScan.registerDemand_phase hd))
    (available_nodup laws _ _ _) hdistinct hcounted hother

end CloverJIT.Allocation
