import CloverJIT.Allocation.FrameLayout

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {frame : FrameLayout T} {scratch : Scratch T}

/-- One key per physical interval. Keep multiplicity so that two intervals
    with the same key would violate uniqueness, even within one slice. -/
def Occupant.originKeys (frame : FrameLayout T) (x : Occupant T) :
    List (Position × T.ProgramStorage) :=
  x.coverage.map fun i => (i.start, (x.location.project frame).storage)

/-- A proof view of the current assignment. Pending slices have no storage. -/
def Assignment.originKeys (s : Assignment bs) (frame : FrameLayout T) :=
  s.occupants.flatMap (Occupant.originKeys frame)

private theorem coverage_properties (part : s.Partitioned)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) {x : Occupant T} (hx : x ∈ s.occupants) :
    (∀ i ∈ x.coverage, i.start < i.stop) ∧
    x.coverage.Pairwise (fun i j => i.stop ≤ j.start) := by
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp hx
  obtain ⟨⟨sl, out⟩, mem, eq⟩ := List.mem_filterMap.mp row
  obtain ⟨_, _, rfl⟩ := Option.map_eq_some_iff.mp eq
  refine ⟨?_, (part i).internalNonOverlap (wf _ (Array.getElem_mem i.isLt)) mem⟩
  intro interval hi
  obtain ⟨run, hr, rfl⟩ := List.mem_map.mp hi
  exact (part i).run_nonempty mem run hr

/-- Within one occupant the starts increase strictly. Across occupants,
    equal starts would force overlap, and equal storage would force a
    conflict. Neither argument needs a completed assignment. -/
theorem Assignment.originKeys_nodup (part : s.Partitioned) (free : s.ConflictFree a)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) : (s.originKeys frame).Nodup := by
  have properties := fun {x} (hx : x ∈ s.occupants) => coverage_properties part wf hx
  apply List.pairwise_flatMap.mpr
  constructor
  · intro x hx
    rw [Occupant.originKeys, List.pairwise_map]
    obtain ⟨positive, ordered⟩ := properties hx
    apply ordered.imp_of_mem
    intro i j hi _ le eq
    exact Nat.ne_of_lt (Nat.lt_of_lt_of_le (positive i hi) le) (Prod.mk.inj eq).1
  · have projected := free.project target laws
    rw [List.pairwise_map] at projected
    apply projected.imp_of_mem
    intro x y hx hy clear k hk l hl eq
    obtain ⟨i, hi, rfl⟩ := List.mem_map.mp hk
    obtain ⟨j, hj, rfl⟩ := List.mem_map.mp hl
    obtain ⟨start, storage⟩ := Prod.mk.inj eq
    have overlap : i.overlaps j := by
      have left := (properties hx).1 i hi
      have right := (properties hy).1 j hj
      rw [Interval.overlaps, start, Nat.max_self, Nat.lt_min]
      exact ⟨start ▸ left, right⟩
    have alias : Location.interferes a (x.project frame).location
        (y.project frame).location = true := by
      simp only [Occupant.project, Location.interferes, decide_eq_true_eq, storage]
      exact target.refl _
    have conflict : (x.project frame).conflicts a (y.project frame) = true := by
      rw [Occupant.conflicts, Bool.and_eq_true]
      exact ⟨alias, List.any_eq_true.mpr ⟨i, hi, List.any_eq_true.mpr
        ⟨j, hj, decide_eq_true overlap⟩⟩⟩
    exact Bool.false_ne_true (clear.symm.trans conflict)

end CloverJIT.Allocation
