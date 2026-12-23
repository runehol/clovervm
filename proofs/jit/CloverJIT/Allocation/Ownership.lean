import CloverJIT.Allocation.Strategy

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {sl : SliceId bs.size}
  {anchor : OccurrenceAnchor}

/-- Each slice consumes exactly the prefix ending at the next index.
    Empty slices consume nothing, even at repeated transfer points. -/
private theorem reconstruct_suffix {ty : T.AllocationType} (os : List (Occurrence T ty))
    (xs : List (Slice T ty)) (lo : Nat)
    (indices : lo :: xs.map Slice.endIdx = xs.map Slice.beginIdx ++ [os.length])
    (ordered : ∀ x ∈ xs, x.beginIdx ≤ x.endIdx) :
    (xs.flatMap fun x => x.selected os) = os.drop lo := by
  induction xs generalizing lo with
  | nil => simp at indices; simp [indices]
  | cons x xs ih =>
    simp only [List.map_cons, List.cons_append, List.cons.injEq] at indices
    obtain ⟨rfl, tail⟩ := indices
    obtain ⟨le, rest⟩ := List.forall_mem_cons.mp ordered
    rw [List.flatMap_cons, ih _ tail rest, Slice.selected]
    simpa only [List.drop_drop, Nat.add_sub_of_le le] using
      List.take_append_drop (x.endIdx - x.beginIdx) (os.drop x.beginIdx)

/-- The final partition recovers the immutable occurrence list in order. -/
theorem ValidPartition.reconstruct {b : Bundle T} {xs : List (Slice T b.allocationType)}
    (h : ValidPartition b xs) :
    (xs.flatMap fun x => x.selected b.occurrences) = b.occurrences := by
  exact reconstruct_suffix b.occurrences xs 0 h.2.1 (fun x hx => (h.2.2.2.1 x hx).1)

namespace Assignment

/-- Ownership refers to a slice in this assignment. The anchor is stable
    across splits, but its owner's index can change. -/
def Owns (s : Assignment bs) (sl : SliceId bs.size) (anchor : OccurrenceAnchor) : Prop :=
  ∃ x, (s.slices sl.bundle)[sl.index]? = some x ∧
    anchor ∈ (x.selected bs[sl.bundle].occurrences).map (·.anchor)

instance : Decidable (s.Owns sl anchor) := by
  unfold Owns
  cases (s.slices sl.bundle)[sl.index]? with
  | none => exact isFalse (by rintro ⟨_, h, _⟩; contradiction)
  | some x =>
    exact decidable_of_iff (anchor ∈ (x.selected bs[sl.bundle].occurrences).map (·.anchor))
      (by simp)

/-- A view for proofs, with no reverse index in the assignment. -/
def ownedEntries (s : Assignment bs) : List (Entry T) :=
  (List.finRange bs.size).flatMap fun i =>
    (s.slices i).flatMap fun x =>
      (x.selected bs[i].occurrences).map fun o => ⟨bs[i].allocationType, o⟩

theorem Partitioned.entries_eq (h : s.Partitioned) :
    s.ownedEntries = bs.toList.flatMap Bundle.entries := by
  have rows : ((List.finRange bs.size).map fun i => bs[i]) = bs.toList := by
    apply List.ext_getElem (by simp)
    intro i hi hj
    rw [List.getElem_map, List.getElem_finRange, Array.getElem_toList]
    rfl
  rw [← rows, List.flatMap_map]
  unfold ownedEntries
  rw [List.flatMap_def, List.flatMap_def]
  apply congrArg List.flatten
  apply List.map_congr_left
  intro i _
  simpa only [Bundle.entries, List.map_flatMap] using
    congrArg (List.map (fun o => (⟨bs[i].allocationType, o⟩ : Entry T))) (h i).reconstruct

theorem Partitioned.conserved (h : s.Partitioned) (packed : PackingCorrect a scan bs) :
    s.ownedEntries.Perm (scan.liveRanges.flatMap LiveRange.entries) :=
  h.entries_eq.symm ▸ packed.conserved

/-- Recover the full scanned occurrence for a demand, including its type,
    timing and location requirement. -/
theorem Partitioned.mem_scan (h : s.Partitioned) (packed : PackingCorrect a scan bs)
    {i : Fin bs.size} {x : Slice T bs[i].allocationType}
    {o : Occurrence T bs[i].allocationType} (hx : x ∈ s.slices i)
    (ho : o ∈ x.selected bs[i].occurrences) :
    (⟨bs[i].allocationType, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries := by
  apply (h.conserved packed).mem_iff.mp
  exact List.mem_flatMap.mpr ⟨i, List.mem_finRange i,
    List.mem_flatMap.mpr ⟨x, hx, List.mem_map.mpr ⟨o, ho, rfl⟩⟩⟩

private def rowAnchors (s : Assignment bs) (i : Fin bs.size) :=
  (s.slices i).flatMap fun x => (x.selected bs[i].occurrences).map (·.anchor)

private theorem anchors_eq (s : Assignment bs) :
    (s.ownedEntries.map fun e => e.snd.anchor) =
      (List.finRange bs.size).flatMap s.rowAnchors := by
  simp only [ownedEntries, List.map_flatMap, List.map_map, Function.comp_def]
  rfl

theorem Partitioned.anchors (h : s.Partitioned) (packed : PackingCorrect a scan bs) :
    (s.ownedEntries.map fun e => e.snd.anchor).Perm scan.anchors := by
  simpa only [LiveRangeScan.anchors, LiveRange.entries, List.map_flatMap, List.map_map,
    Function.comp_def] using (h.conserved packed).map (fun e => e.snd.anchor)

/-- The scan supplies exactly the anchors owned in the current assignment. -/
theorem Partitioned.mem_anchors_iff (h : s.Partitioned) (packed : PackingCorrect a scan bs) :
    anchor ∈ scan.anchors ↔ ∃ id, s.Owns id anchor := by
  rw [← (h.anchors packed).mem_iff, anchors_eq, List.mem_flatMap]
  constructor
  · rintro ⟨i, _, mem⟩
    obtain ⟨x, hx, ha⟩ := List.mem_flatMap.mp mem
    obtain ⟨j, hj, eq⟩ := List.getElem_of_mem hx
    exact ⟨⟨i, j⟩, x, List.getElem?_eq_some_iff.mpr ⟨hj, eq⟩, ha⟩
  · rintro ⟨id, x, hx, ha⟩
    exact ⟨id.bundle, List.mem_finRange _, List.mem_flatMap.mpr
      ⟨x, List.mem_of_getElem? hx, ha⟩⟩

/-- In a concatenation with no duplicates, a shared key determines the row index. -/
private theorem same_index {α β : Type} {xs : List α} {f : α → List β} {key : β}
    (unique : (xs.flatMap f).Nodup) {i j : Nat} {x y : α}
    (hi : xs[i]? = some x) (hj : xs[j]? = some y)
    (hx : key ∈ f x) (hy : key ∈ f y) : i = j := by
  obtain ⟨li, rfl⟩ := List.getElem?_eq_some_iff.mp hi
  obtain ⟨lj, rfl⟩ := List.getElem?_eq_some_iff.mp hj
  have disjoint := List.pairwise_iff_getElem.mp (List.pairwise_flatMap.mp unique).2
  rcases Nat.lt_trichotomy i j with lt | eq | gt
  · exact False.elim (disjoint i j li lj lt _ hx _ hy rfl)
  · exact eq
  · exact False.elim (disjoint j i lj li gt _ hy _ hx rfl)

/-- The outer row in both occurrence and origin ownership is a bundle. -/
theorem same_bundle_index {β : Type} {n : Nat} {f : Fin n → List β} {key : β}
    (unique : ((List.finRange n).flatMap f).Nodup) {i j : Fin n}
    (left : key ∈ f i) (right : key ∈ f j) : i = j := by
  have atIndex (i : Fin n) : (List.finRange n)[i.val]? = some i := by
    rw [List.getElem?_eq_getElem (by simp), List.getElem_finRange]
    rfl
  exact Fin.ext (same_index unique (atIndex i) (atIndex j) left right)

theorem Partitioned.owner_eq (h : s.Partitioned) (packed : PackingCorrect a scan bs)
    {other : SliceId bs.size} (left : s.Owns sl anchor) (right : s.Owns other anchor) :
    sl = other := by
  have unique := packed.unique
  rw [← h.entries_eq, anchors_eq] at unique
  rcases sl with ⟨i, m⟩
  rcases other with ⟨j, n⟩
  obtain ⟨x, hx, ax⟩ := left
  obtain ⟨y, hy, ay⟩ := right
  have row : i = j := same_bundle_index unique (i := i) (j := j)
    (List.mem_flatMap.mpr ⟨x, List.mem_of_getElem? hx, ax⟩)
    (List.mem_flatMap.mpr ⟨y, List.mem_of_getElem? hy, ay⟩)
  subst j
  have inner : (s.rowAnchors i).Nodup :=
    (List.pairwise_flatMap.mp unique).1 i (List.mem_finRange i)
  have idx : m = n := same_index inner hx hy ax ay
  rw [idx]

theorem Partitioned.unique_owner (h : s.Partitioned) (packed : PackingCorrect a scan bs)
    (mem : anchor ∈ scan.anchors) :
    ∃ id, s.Owns id anchor ∧ ∀ other, s.Owns other anchor → other = id := by
  obtain ⟨id, owns⟩ := (h.mem_anchors_iff packed).mp mem
  exact ⟨id, owns, fun _ h' => h.owner_eq packed h' owns⟩

end Assignment
end CloverJIT.Allocation
