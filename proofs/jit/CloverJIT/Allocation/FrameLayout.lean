import CloverJIT.Allocation.Publication
import CloverJIT.Allocation.PlaceProofs

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {t u : T.AllocationType}
  {s : Assignment bs} {a : AllocationTarget T} {frame : FrameLayout T} {scratch : Scratch T}

/-- Quantify over assigned slices, including bridges with no occurrences.
    Only used locations contribute to the frame layout obligations. -/
def Assignment.UsesLocation (s : Assignment bs) (loc : Location T t) : Prop :=
  ∃ coverage, (⟨t, loc, coverage⟩ : Occupant T) ∈ s.occupants

theorem Assignment.usesLocation {i : Fin bs.size} {x : Slice T bs[i].allocationType}
    {loc : Location T bs[i].allocationType}
    (hx : x ∈ s.slices i) (assigned : x.location = some loc) : s.UsesLocation loc := by
  rw [← SliceEntry.fst_entries (s.slices i)] at hx
  obtain ⟨⟨y, out⟩, mem, eq⟩ := List.mem_map.mp hx
  change y = x at eq
  subst y
  exact ⟨x.coverage bs[i].occurrences out, List.mem_flatMap.mpr ⟨i, List.mem_finRange _,
    List.mem_filterMap.mpr ⟨(x, out), mem, by simp [assigned]⟩⟩⟩

theorem Assignment.LocationsLegal.used_accepts (legal : s.LocationsLegal a)
    {loc : Location T t} (used : s.UsesLocation loc) :
    ∃ (x : Slice T t) (os : List (Occurrence T t)), x.accepts a os loc ∧
      ∀ o ∈ os, (⟨t, o⟩ : Entry T) ∈ bs.toList.flatMap Bundle.entries := by
  obtain ⟨coverage, mem⟩ := used
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp mem
  obtain ⟨⟨x, out⟩, pair, eq⟩ := List.mem_filterMap.mp row
  have hx : x ∈ s.slices i :=
    (SliceEntry.fst_entries (s.slices i)) ▸ List.mem_map_of_mem (f := Prod.fst) pair
  obtain ⟨l, assigned, eq⟩ := Option.map_eq_some_iff.mp eq
  cases eq
  refine ⟨x, bs[i].occurrences, legal i x hx l (by simp [assigned]), ?_⟩
  intro o ho
  exact List.mem_flatMap.mpr ⟨bs[i], by simp,
    List.mem_map_of_mem ho⟩

/-- Recover the placement check even for a slice with no occurrences. -/
theorem Assignment.LocationsLegal.used_valid (legal : s.LocationsLegal a) {loc : Location T t}
    (used : s.UsesLocation loc) :
    match loc with
    | .physical p => a.validFixed p = true
    | .spill id => id.size = T.width t := by
  obtain ⟨_, _, accepts, _⟩ := legal.used_accepts used
  cases loc <;> simp only [Slice.accepts, Bool.and_eq_true, beq_iff_eq] at accepts
  · exact accepts.1.1
  · exact accepts.1

/-- Frame layout places spill slots apart from fixed cells. An ID shared
    across allocation types still denotes one whole storage identity.
    The obligations hold even between slices with disjoint lifetimes. -/
structure FrameLayoutLaws (a : AllocationTarget T) (s : Assignment bs)
    (frame : FrameLayout T) : Prop where
  spillAligned : ∀ {t} {id : SpillSlotId},
    s.UsesLocation (t := t) (.spill id) →
    (a.stackLocation (frame t id)).byteOffset % (id.size : Int) = 0
  sameLocation : ∀ {t u} (id : SpillSlotId),
    s.UsesLocation (t := t) (.spill id) → s.UsesLocation (t := u) (.spill id) →
    a.stackLocation (frame t id) = a.stackLocation (frame u id)
  distinctSlots : ∀ {t u} {i j : SpillSlotId},
    s.UsesLocation (t := t) (.spill i) → s.UsesLocation (t := u) (.spill j) → i ≠ j →
    ¬ a.interferes (.program (T.stackStorage (frame t i))) (.program (T.stackStorage (frame u j)))
  spillFixed : ∀ {t u} {id : SpillSlotId} {cell : T.StackAccess u},
    s.UsesLocation (t := t) (.spill id) → s.UsesLocation (.physical (.stack cell)) →
    ¬ a.interferes (.program (T.stackStorage (frame t id))) (.program (T.stackStorage cell))

namespace FrameLayoutLaws

/-- A legal use fixes the width to the slot size. Layout supplies the area and offset. -/
theorem sameSlot (laws : FrameLayoutLaws a s frame) (target : TargetLaws a scratch)
    (legal : s.LocationsLegal a) (id : SpillSlotId)
    (hx : s.UsesLocation (t := t) (.spill id)) (hy : s.UsesLocation (t := u) (.spill id)) :
    T.stackStorage (frame t id) = T.stackStorage (frame u id) :=
  target.stackStorage_eq _ _ ((legal.used_valid hx).symm.trans (legal.used_valid hy))
    (laws.sameLocation id hx hy)

private theorem spill_physical (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
    {id : SpillSlotId} {y : ProgramLocation T u}
    (hx : s.UsesLocation (t := t) (.spill id)) (hy : s.UsesLocation (.physical y)) :
    ¬ a.interferes (.program (T.stackStorage (frame t id))) (.program y.storage) := by
  cases y with
  | reg r => exact fun h => target.registerStack r (frame t id) (target.symm _ _ h)
  | stack _ => exact laws.spillFixed hx hy

/-- Projection cannot introduce interference, even without location legality. -/
theorem reflects (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
    {x : Location T t} {y : Location T u} (hx : s.UsesLocation x) (hy : s.UsesLocation y)
    (alias : a.interferes (.program (x.project frame).storage) (.program (y.project frame).storage)) :
    Location.interferes a x y = true := by
  cases x with
  | physical x =>
    cases y with
    | physical => exact decide_eq_true alias
    | spill => exact (laws.spill_physical target hy hx (target.symm _ _ alias)).elim
  | spill i =>
    cases y with
    | physical => exact (laws.spill_physical target hx hy alias).elim
    | spill j =>
      exact beq_iff_eq.mpr (Decidable.byContradiction fun ne => laws.distinctSlots hx hy ne alias)

/-- Legal projections also preserve interference across allocation types. -/
theorem project_iff (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
    (legal : s.LocationsLegal a)
    {x : Location T t} {y : Location T u} (hx : s.UsesLocation x) (hy : s.UsesLocation y) :
    a.interferes (.program (x.project frame).storage) (.program (y.project frame).storage) ↔
      Location.interferes a x y = true := by
  refine ⟨laws.reflects target hx hy, ?_⟩
  intro before
  cases x with
  | physical =>
    cases y with
    | physical => exact of_decide_eq_true before
    | spill => contradiction
  | spill i =>
    cases y with
    | physical => contradiction
    | spill j =>
      have eq : i = j := eq_of_beq before
      subst j
      rw [Location.project, Location.project, ProgramLocation.storage, ProgramLocation.storage,
        laws.sameSlot target legal i hx hy]
      exact target.refl _

end FrameLayoutLaws

/-- Projection changes only the storage, preserving every interval. -/
def Occupant.project (frame : FrameLayout T) (x : Occupant T) : Occupant T :=
  { x with location := .physical (x.location.project frame) }

theorem Occupant.project_conflicts (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (legal : s.LocationsLegal a) {x y : Occupant T}
    (hx : x ∈ s.occupants) (hy : y ∈ s.occupants) :
    (x.project frame).conflicts a (y.project frame) = x.conflicts a y := by
  have eq := laws.project_iff target legal (x := x.location) (y := y.location)
    ⟨x.coverage, hx⟩ ⟨y.coverage, hy⟩
  simp [conflicts, project, Location.interferes, eq]

theorem Assignment.ConflictFree.project (free : s.ConflictFree a) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) :
    (s.occupants.map (Occupant.project frame)).Pairwise fun x y => x.conflicts a y = false := by
  rw [List.pairwise_map]
  apply free.imp_of_mem
  intro x y hx hy h
  apply Bool.eq_false_iff.mpr
  intro conflict
  obtain ⟨alias, overlap⟩ := Bool.and_eq_true_iff.mp conflict
  have before := laws.reflects target (x := x.location) (y := y.location)
    ⟨x.coverage, hx⟩ ⟨y.coverage, hy⟩ (of_decide_eq_true alias)
  exact Bool.false_ne_true (h.symm.trans (Bool.and_eq_true_iff.mpr ⟨before, overlap⟩))

end CloverJIT.Allocation
