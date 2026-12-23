import CloverJIT.Allocation.FrameLayout
import CloverJIT.Allocation.Ownership

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {frame : FrameLayout T} {scratch : Scratch T}

namespace Assignment

/-- Retain bundle ownership until the proof no longer needs its type. -/
def bundleRuns (s : Assignment bs) (frame : FrameLayout T) (i : Fin bs.size) :
    List (Run × T.ProgramStorage) :=
  (Slice.withOutgoing (s.slices i)).flatMap fun (sl, out) =>
    match sl.location with
    | none => []
    | some loc => (sl.runs bs[i].occurrences out).map fun r =>
        (r, (loc.project frame).storage)

def assignedRuns (s : Assignment bs) (frame : FrameLayout T) : List (Run × T.ProgramStorage) :=
  (List.finRange bs.size).flatMap (s.bundleRuns frame)

def assignedOrigins (s : Assignment bs) (frame : FrameLayout T) :=
  (s.assignedRuns frame).map fun x => (x.1.origin, x.2)

def originKeys (s : Assignment bs) (frame : FrameLayout T) :=
  (s.assignedRuns frame).map fun x => (x.1.origin.start, x.2)

theorem assignedOrigins_keys (s : Assignment bs) (frame : FrameLayout T) :
    ((s.assignedOrigins frame).map fun x => (x.1.start, x.2)) = s.originKeys frame := by
  rw [assignedOrigins, List.map_map]
  rfl

theorem mem_bundleRuns {i : Fin bs.size} {x : Slice T bs[i].allocationType}
    {out : Option Position} {l : Location T bs[i].allocationType} {r : Run}
    (hx : (x, out) ∈ Slice.withOutgoing (s.slices i)) (loc : x.location = some l)
    (hr : r ∈ x.runs bs[i].occurrences out) :
    (r, (l.project frame).storage) ∈ s.bundleRuns frame i := by
  refine List.mem_flatMap.mpr ⟨(x, out), hx, ?_⟩
  simp only [loc]
  exact List.mem_map_of_mem hr

theorem mem_assignedRuns {i : Fin bs.size} {x : Slice T bs[i].allocationType}
    {out : Option Position} {l : Location T bs[i].allocationType} {r : Run}
    (hx : (x, out) ∈ Slice.withOutgoing (s.slices i)) (loc : x.location = some l)
    (hr : r ∈ x.runs bs[i].occurrences out) :
    (r, (l.project frame).storage) ∈ s.assignedRuns frame := by
  exact List.mem_flatMap.mpr ⟨i, List.mem_finRange _, mem_bundleRuns hx loc hr⟩

theorem mem_assignedOrigins_iff {o : Origin} {d : T.ProgramStorage} :
    (o, d) ∈ s.assignedOrigins frame ↔
      ∃ i r, (r, d) ∈ s.bundleRuns frame i ∧ r.origin = o := by
  constructor
  · intro mem
    obtain ⟨⟨r, e⟩, runs, eq⟩ := List.mem_map.mp mem
    obtain ⟨org, rfl⟩ := Prod.mk.inj eq
    obtain ⟨i, _, hr⟩ := List.mem_flatMap.mp runs
    exact ⟨i, r, hr, org⟩
  · rintro ⟨i, r, hr, rfl⟩
    exact List.mem_map.mpr ⟨(r, d), List.mem_flatMap.mpr ⟨i, List.mem_finRange _, hr⟩, rfl⟩

/-- Equal origin keys determine a bundle even for structurally identical runs. -/
theorem originKey_owner (unique : (s.originKeys frame).Nodup)
    {i j : Fin bs.size} {r t : Run} {d e : T.ProgramStorage}
    (hr : (r, d) ∈ s.bundleRuns frame i) (ht : (t, e) ∈ s.bundleRuns frame j)
    (start : r.origin.start = t.origin.start) (storage : d = e) : i = j := by
  rw [originKeys, assignedRuns, List.map_flatMap] at unique
  apply same_bundle_index (key := (r.origin.start, d)) unique (i := i) (j := j)
  · exact List.mem_map.mpr ⟨(r, d), hr, rfl⟩
  · exact List.mem_map.mpr ⟨(t, e), ht, Prod.ext start.symm storage.symm⟩

theorem assignedRun_nonempty (part : s.Partitioned) {row : Run × T.ProgramStorage}
    (mem : row ∈ s.assignedRuns frame) : row.1.origin.start < row.1.stop := by
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp mem
  obtain ⟨⟨x, out⟩, hx, runs⟩ := List.mem_flatMap.mp row
  dsimp only at runs
  split at runs
  · contradiction
  · obtain ⟨r, hr, rfl⟩ := List.mem_map.mp runs
    exact (part i).run_nonempty hx r hr

/-- Forgetting origins recovers the allocator's occupancy intervals,
    including their order and multiplicity. -/
private theorem assignedRuns_intervals (s : Assignment bs) (frame : FrameLayout T) :
    ((s.assignedRuns frame).map fun x => (x.1.interval, x.2)) =
      s.occupants.flatMap fun x =>
        x.coverage.map fun i => (i, (x.location.project frame).storage) := by
  rw [assignedRuns, List.map_flatMap, occupants, List.flatMap_assoc]
  apply congrArg List.flatten
  apply List.map_congr_left
  intro i _
  unfold bundleRuns
  induction Slice.withOutgoing (s.slices i) with
  | nil => rfl
  | cons entry xs ih =>
    obtain ⟨sl, out⟩ := entry
    rw [List.flatMap_cons, List.map_append, ih]
    cases e : sl.location <;>
      simp [e, Slice.coverage, List.map_map, Function.comp_def]

/-- Runs of one slice are ordered and disjoint. Across slices, overlap at
    the same projected storage would be an allocation conflict. -/
theorem assignedRuns_disjoint (part : s.Partitioned) (free : s.ConflictFree a)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) :
    (s.assignedRuns frame).Pairwise fun x y =>
      x.2 = y.2 → ¬ x.1.interval.overlaps y.1.interval := by
  let disjoint := fun x y : Interval × T.ProgramStorage => x.2 = y.2 → ¬ x.1.overlaps y.1
  suffices h : ((s.assignedRuns frame).map fun x => (x.1.interval, x.2)).Pairwise disjoint from
    List.pairwise_map.mp h
  rw [assignedRuns_intervals, List.pairwise_flatMap]
  constructor
  · intro x hx
    obtain ⟨i, _, row⟩ := List.mem_flatMap.mp hx
    obtain ⟨⟨sl, out⟩, mem, eq⟩ := List.mem_filterMap.mp row
    obtain ⟨_, _, rfl⟩ := Option.map_eq_some_iff.mp eq
    rw [List.pairwise_map]
    apply ((part i).internalNonOverlap (wf _ (Array.getElem_mem i.isLt)) mem).imp
    intro u v le _ overlap
    change u.overlaps v at overlap
    exact Nat.not_lt.mpr (Nat.le_trans (Nat.min_le_left _ _)
      (Nat.le_trans le (Nat.le_max_right _ _))) overlap
  · have projected := free.project target laws
    rw [List.pairwise_map] at projected
    apply projected.imp
    intro x y clear k hk l hl
    obtain ⟨i, hi, rfl⟩ := List.mem_map.mp hk
    obtain ⟨j, hj, rfl⟩ := List.mem_map.mp hl
    change (x.location.project frame).storage = (y.location.project frame).storage → ¬ i.overlaps j
    intro storage overlap
    have alias : Location.interferes a (x.project frame).location
        (y.project frame).location = true := by
      simp only [Occupant.project, Location.interferes, decide_eq_true_eq, storage]
      exact target.refl _
    apply Bool.false_ne_true
    rw [← clear, Occupant.conflicts, Bool.and_eq_true]
    exact ⟨alias, List.any_eq_true.mpr ⟨i, hi, List.any_eq_true.mpr
      ⟨j, hj, decide_eq_true overlap⟩⟩⟩

private theorem same_key {A B : Type} {xs : List A} {key : A → B} {x y : A}
    (unique : (xs.map key).Nodup) (hx : x ∈ xs) (hy : y ∈ xs) (eq : key x = key y) :
    x = y := by
  obtain ⟨i, hi, rfl⟩ := List.getElem_of_mem hx
  obtain ⟨j, hj, rfl⟩ := List.getElem_of_mem hy
  have ne := List.pairwise_iff_getElem.mp (List.pairwise_map.mp unique)
  rcases Nat.lt_trichotomy i j with lt | rfl | gt
  · exact (ne i j hi hj lt eq).elim
  · rfl
  · exact (ne j i hj hi gt eq.symm).elim

/-- The definition anchor is determined by the start and projected storage. -/
theorem definitionAnchor_eq (unique : (s.originKeys frame).Nodup)
    {x y : OccurrenceAnchor} {p : Position} {loc : T.ProgramStorage}
    (hx : (.definition x p, loc) ∈ s.assignedOrigins frame)
    (hy : (.definition y p, loc) ∈ s.assignedOrigins frame) : x = y := by
  rw [← assignedOrigins_keys] at unique
  have eq := same_key unique hx hy rfl
  exact (Origin.definition.inj (Prod.mk.inj eq).1).1

private theorem overlap_at {i j : Interval} {p : Position}
    (hi : i.contains p) (hj : j.contains p) : i.overlaps j :=
  Nat.lt_of_le_of_lt (Nat.max_le.mpr ⟨hi.1, hj.1⟩) (Nat.lt_min.mpr ⟨hi.2, hj.2⟩)

theorem originKeys_nodup (part : s.Partitioned) (free : s.ConflictFree a)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) : (s.originKeys frame).Nodup := by
  rw [originKeys, List.Nodup, List.pairwise_map]
  apply (assignedRuns_disjoint part free wf target laws).imp_of_mem
  intro x y hx hy disjoint eq
  obtain ⟨start, storage⟩ := Prod.mk.inj eq
  exact disjoint storage (overlap_at (p := y.1.origin.start)
    ⟨Nat.le_of_eq start, start ▸ assignedRun_nonempty part hx⟩
    ⟨Nat.le_refl _, assignedRun_nonempty part hy⟩)

/-- At any numerical position, each occupied storage identifies one run. -/
theorem occupiedStorage_nodup (part : s.Partitioned) (free : s.ConflictFree a)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (p : Position) :
    (((s.assignedRuns frame).filter fun x => decide (x.1.interval.contains p)).map Prod.snd).Nodup := by
  rw [List.Nodup, List.pairwise_map, List.pairwise_filter]
  apply (assignedRuns_disjoint part free wf target laws).imp
  intro x y disjoint hx hy eq
  exact disjoint eq (overlap_at (p := p) (of_decide_eq_true hx) (of_decide_eq_true hy))

theorem occupyingRun_eq (part : s.Partitioned) (free : s.ConflictFree a)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) {p : Position} {d : T.ProgramStorage} {r t : Run}
    (hr : (r, d) ∈ s.assignedRuns frame) (ht : (t, d) ∈ s.assignedRuns frame)
    (left : r.interval.contains p) (right : t.interval.contains p) : r = t := by
  have eq := same_key (occupiedStorage_nodup part free wf target laws p)
    (List.mem_filter.mpr ⟨hr, decide_eq_true left⟩)
    (List.mem_filter.mpr ⟨ht, decide_eq_true right⟩) rfl
  exact (Prod.mk.inj eq).1

end Assignment
end CloverJIT.Allocation
