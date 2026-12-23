import CloverJIT.Allocation.Publication
import CloverJIT.Allocation.PlaceProofs

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {t u : T.AllocationType}
  {s : Assignment bs} {a : AllocationTarget T} {frame : FrameLayout T} {scratch : Scratch T}

/-- Quantify over assigned slices, including bridges with no occurrences.
    Unused slots and fixed cells outside this allocation impose no obligations. -/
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

/-- Frame layout owns the relationships between stack cells. An ID shared
    across allocation types still denotes one whole storage identity.
    The obligations hold even between slices with disjoint lifetimes. -/
structure FrameLayoutLaws (a : AllocationTarget T) (s : Assignment bs)
    (frame : FrameLayout T) : Prop where
  sameSlot : ∀ {t u} (id : SpillSlotId),
    s.UsesLocation (t := t) (.spill id) → s.UsesLocation (t := u) (.spill id) →
    T.stackStorage (frame t id) = T.stackStorage (frame u id)
  distinctSlots : ∀ {t u} {i j : SpillSlotId},
    s.UsesLocation (t := t) (.spill i) → s.UsesLocation (t := u) (.spill j) → i ≠ j →
    ¬ a.interferes (.program (T.stackStorage (frame t i))) (.program (T.stackStorage (frame u j)))
  spillFixed : ∀ {t u} {id : SpillSlotId} {cell : T.StackAccess u},
    s.UsesLocation (t := t) (.spill id) → s.UsesLocation (.physical (.stack cell)) →
    ¬ a.interferes (.program (T.stackStorage (frame t id))) (.program (T.stackStorage cell))
  fixedAlias : ∀ {t u} {x : T.StackAccess t} {y : T.StackAccess u},
    s.UsesLocation (.physical (.stack x)) → s.UsesLocation (.physical (.stack y)) →
    a.interferes (.program (T.stackStorage x)) (.program (T.stackStorage y)) →
    T.stackStorage x = T.stackStorage y

namespace FrameLayoutLaws

private theorem spill_physical (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
    {id : SpillSlotId} {y : ProgramLocation T u}
    (hx : s.UsesLocation (t := t) (.spill id)) (hy : s.UsesLocation (.physical y)) :
    ¬ a.interferes (.program (T.stackStorage (frame t id))) (.program y.storage) := by
  cases y with
  | reg r => exact fun h => target.registerStack r (frame t id) (target.symm _ _ h)
  | stack _ => exact laws.spillFixed hx hy

/-- Physical projection neither introduces nor loses interference. The
    allocation types may differ, including for reads and writes of one slot. -/
theorem project_iff (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
    {x : Location T t} {y : Location T u} (hx : s.UsesLocation x) (hy : s.UsesLocation y) :
    a.interferes (.program (x.project frame).storage) (.program (y.project frame).storage) ↔
      Location.interferes a x y = true := by
  cases x with
  | physical x =>
    cases y with
    | physical y => simp [Location.project, Location.interferes]
    | spill j =>
      exact iff_of_false (fun h => laws.spill_physical target hy hx (target.symm _ _ h))
        (by simp [Location.interferes])
  | spill i =>
    cases y with
    | physical y =>
      exact iff_of_false (laws.spill_physical target hx hy) (by simp [Location.interferes])
    | spill j =>
      simp only [Location.project, ProgramLocation.storage, Location.interferes, beq_iff_eq]
      constructor
      · intro overlap
        by_cases eq : i = j
        · exact eq
        exact False.elim (laws.distinctSlots hx hy eq overlap)
      · rintro rfl
        rw [laws.sameSlot i hx hy]
        exact target.refl _

end FrameLayoutLaws

/-- Projection changes only the storage, preserving every interval. -/
def Occupant.project (frame : FrameLayout T) (x : Occupant T) : Occupant T :=
  { x with location := .physical (x.location.project frame) }

theorem Occupant.project_conflicts (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) {x y : Occupant T}
    (hx : x ∈ s.occupants) (hy : y ∈ s.occupants) :
    (x.project frame).conflicts a (y.project frame) = x.conflicts a y := by
  have eq := laws.project_iff target (x := x.location) (y := y.location)
    ⟨x.coverage, hx⟩ ⟨y.coverage, hy⟩
  simp [conflicts, project, Location.interferes, eq]

theorem Assignment.ConflictFree.project (free : s.ConflictFree a) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) :
    (s.occupants.map (Occupant.project frame)).Pairwise fun x y => x.conflicts a y = false := by
  rw [List.pairwise_map]
  apply free.imp_of_mem
  intro x y hx hy h
  exact (Occupant.project_conflicts target laws hx hy).trans h

end CloverJIT.Allocation
