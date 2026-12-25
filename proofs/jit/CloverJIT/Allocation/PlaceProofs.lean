import CloverJIT.Allocation.Place
import CloverJIT.Allocation.SplittabilityProofs

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {a : AllocationTarget T} {w : Weight T}

theorem Slice.priority_location (x : Slice T ty) (w : Weight T)
    (os : List (Occurrence T ty)) (out : Option Position) (loc : Option (Location T ty)) :
    ({ x with location := loc } : Slice T ty).priority w os out = x.priority w os out := rfl

theorem ValidPartition.mandatory_rank {b : Bundle T} {ss : List (Slice T b.allocationType)}
    {x : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (mem : (x, out) ∈ Slice.withOutgoing ss) (ne : x.beginIdx < x.endIdx)
    (no : x.splittable b.occurrences out = false) :
    ∃ o, x.selected b.occurrences = [o] ∧ x.coverage b.occurrences out = [o.minimumCoverage] ∧
      x.rank b.occurrences out = o.rank := by
  obtain ⟨o, xs, cov⟩ := h.unsplittable_minimum mem ne no
  have head := congrArg List.head? xs
  simp [Slice.selected, List.head?_take, List.head?_drop,
    show x.endIdx - x.beginIdx ≠ 0 by omega] at head
  exact ⟨o, xs, cov, by simp [Slice.rank, no, Nat.ne_of_lt ne, head]⟩

namespace SliceEntry

def shape (e : SliceEntry T ty) := e.setLocation none

private theorem shape_evict (a : AllocationTarget T) (inc : Occupant T)
    (os : List (Occurrence T ty)) (xs : List (SliceEntry T ty)) :
    (xs.map (evict a inc os)).map shape = xs.map shape := by
  rw [List.map_map]
  apply List.map_congr_left
  intro e _
  simp only [Function.comp_apply, evict]
  split <;> rfl

theorem fst_entries (xs : List (Slice T ty)) :
    (Slice.withOutgoing xs).map Prod.fst = xs := by
  induction xs with
  | nil => rfl
  | cons x xs ih => simp only [Slice.withOutgoing, List.map_cons, ih]

/-- Recomputing outgoing points after changing locations recovers the
    exact same endpoints, including those of neighbouring slices. -/
private theorem rebuild {xs : List (Slice T ty)} {ys : List (SliceEntry T ty)}
    (eq : ys.map shape = (Slice.withOutgoing xs).map shape) :
    Slice.withOutgoing (ys.map Prod.fst) = ys := by
  induction xs generalizing ys with
  | nil => cases ys <;> simp_all [Slice.withOutgoing]
  | cons x xs ih =>
    simp only [Slice.withOutgoing, List.map_cons] at eq
    obtain ⟨e, rest, rfl, he, tail⟩ := List.map_eq_cons_iff.mp eq
    have inc : e.1.incoming = x.incoming := congrArg (fun z => z.1.incoming) he
    have next : (rest.map Prod.fst).head?.bind Slice.incoming = xs.head?.bind Slice.incoming := by
      have t := congrArg (fun l => (l.map Prod.fst).head?.bind Slice.incoming) tail
      simp only [List.map_map, Function.comp_def, shape, setLocation, List.head?_map] at t
      rw [← fst_entries xs]
      simpa [List.head?_map, Option.bind_map, Function.comp_def] using t
    simp only [List.map_cons, Slice.withOutgoing, ih tail, next, Slice.outgoing, inc]
    have ho : e.2 = x.outgoing (xs.head?.bind Slice.incoming) := congrArg Prod.snd he
    unfold Slice.outgoing at ho
    rw [← ho]

private theorem same_partition {b : Bundle T} {xs ys : List (Slice T b.allocationType)}
    (eq : (Slice.withOutgoing ys).map shape = (Slice.withOutgoing xs).map shape)
    (v : ValidPartition b xs) : ValidPartition b ys := by
  let clear := fun s : Slice T b.allocationType =>
    ({ s with location := none } : Slice T b.allocationType)
  have core : ys.map clear = xs.map clear := by
    rw [← fst_entries ys, ← fst_entries xs, List.map_map, List.map_map]
    have h := congrArg (List.map Prod.fst) eq
    rw [List.map_map, List.map_map] at h
    exact h
  have iff (ss : List (Slice T b.allocationType)) :
      ValidPartition b (ss.map clear) ↔ ValidPartition b ss := by
    have out : Slice.withOutgoing (ss.map clear) = (Slice.withOutgoing ss).map shape := by
      have same : ((Slice.withOutgoing ss).map shape).map shape =
          (Slice.withOutgoing ss).map shape := by rw [List.map_map]; rfl
      have h := rebuild same
      have m : ((Slice.withOutgoing ss).map shape).map Prod.fst = ss.map clear := by
        conv => rhs; rw [← fst_entries ss]
        rw [List.map_map, List.map_map]
        rfl
      rwa [m] at h
    simp only [ValidPartition, out, List.isEmpty_map, List.map_map, List.head?_map,
      Option.bind_map, List.forall_mem_map, List.flatMap_map]
    rfl
  exact (iff ys).mp (core.symm ▸ (iff xs).mpr v)

end SliceEntry

namespace Assignment

variable {bs : Array (Bundle T)} {s t : Assignment bs} {i : Fin bs.size} {n : Nat}
  {loc : Location T bs[i].allocationType}
  {pre post : List (SliceEntry T bs[i].allocationType)} {e : SliceEntry T bs[i].allocationType}

theorem place_parts (step : s.place a w i n loc = some t) :
    ∃ pre e post, pre.length = n ∧ s.entries i = pre ++ e :: post ∧ e.1.location = none ∧
      e.1.accepts a bs[i].occurrences loc ∧
      s.permits a w (e.atLocation bs[i].occurrences loc) (e.1.priority w bs[i].occurrences e.2) ∧
      t = s.install a i pre post e loc := by
  unfold place at step
  simp only [snapshot_eq] at step
  cases eq : (s.entries i).drop n with
  | nil => simp [eq] at step
  | cons e post =>
    simp only [eq] at step
    split at step
    · rename_i checks
      simp only [Bool.and_eq_true, Option.isNone_iff_eq_none] at checks
      have len := congrArg List.length eq
      simp only [List.length_drop, List.length_cons] at len
      exact ⟨(s.entries i).take n, e, post, by rw [List.length_take]; omega,
        by rw [← eq, List.take_append_drop], checks.1.1, checks.1.2, checks.2,
        (Option.some.inj step).symm⟩
    · contradiction


open SliceEntry

/-- Exact effects in the selected bundle, including conflicts with siblings. -/
theorem install_selected (a : AllocationTarget T) (loc : Location T bs[i].allocationType)
    (eq : s.entries i = pre ++ e :: post) :
    let clear := evict a (e.atLocation bs[i].occurrences loc) bs[i].occurrences
    (s.install a i pre post e loc).entries i =
      pre.map clear ++ e.setLocation (some loc) :: post.map clear := by
  simp only [install, entries, replace, dite_true]
  apply rebuild (xs := s.slices i)
  change _ = (s.entries i).map shape
  simp only [eq, List.map_append, List.map_cons, shape_evict]
  rfl

/-- All other bundles undergo just the same conflict filter. -/
theorem install_other (a : AllocationTarget T) (loc : Location T bs[i].allocationType)
    (j : Fin bs.size) (ne : i ≠ j) :
    (s.install a i pre post e loc).entries j =
      (s.entries j).map (evict a (e.atLocation bs[i].occurrences loc) bs[j].occurrences) := by
  simp only [install, entries, replace, ne, dite_false]
  exact rebuild (shape_evict _ _ _ _)

theorem install_shape (a : AllocationTarget T) (loc : Location T bs[i].allocationType)
    (eq : s.entries i = pre ++ e :: post) (j : Fin bs.size) :
    ((s.install a i pre post e loc).entries j).map shape = (s.entries j).map shape := by
  by_cases h : i = j
  · subst j
    rw [install_selected a loc eq, eq]
    simp only [List.map_append, List.map_cons, shape_evict]
    rfl
  · rw [install_other a loc j h, shape_evict]

theorem place_priorities (step : s.place a w i n loc = some t) (j : Fin bs.size) :
    let priority := fun z : SliceEntry T bs[j].allocationType =>
      z.1.priority w bs[j].occurrences z.2
    (t.entries j).map priority = (s.entries j).map priority := by
  obtain ⟨_, _, _, _, eq, _, _, _, rfl⟩ := place_parts step
  let priority := fun z : SliceEntry T bs[j].allocationType =>
    z.1.priority w bs[j].occurrences z.2
  have h := congrArg (List.map priority) (install_shape a loc eq j)
  rw [List.map_map, List.map_map] at h
  exact h

theorem permits_victim {inc : Occupant T} {p : Priority} (ok : s.permits a w inc p)
    {j : Fin bs.size} {z : SliceEntry T bs[j].allocationType}
    (mem : z ∈ s.entries j) (hit : z.victim a inc bs[j].occurrences) :
    (∃ l, inc.location = .physical l) ∧
      (z.1.priority w bs[j].occurrences z.2).lower p := by
  have conflicts := ((Bool.and_eq_true _ _).mp ok).2
  have check := List.all_eq_true.mp (List.all_eq_true.mp conflicts j (List.mem_finRange j)) z mem
  rw [hit] at check
  cases h : inc.location <;> simp [h] at check ⊢
  exact check

private def legal (a : AllocationTarget T) (os : List (Occurrence T ty))
    (z : SliceEntry T ty) := ∀ l ∈ z.1.location.toList, z.1.accepts a os l = true

private theorem legal_iff (s : Assignment bs) (a : AllocationTarget T) :
    s.LocationsLegal a ↔ ∀ j, ∀ z ∈ s.entries j, legal a bs[j].occurrences z := by
  unfold LocationsLegal
  apply forall_congr'
  intro j
  conv => lhs; rw [← fst_entries (s.slices j), List.forall_mem_map]
  rfl

private theorem legal_evict {os : List (Occurrence T ty)} {z : SliceEntry T ty}
    (inc : Occupant T) (h : legal a os z) : legal a os (evict a inc os z) := by
  unfold evict
  split
  · simp [legal, setLocation]
  · exact h

private theorem install_legal (old : s.LocationsLegal a) (eq : s.entries i = pre ++ e :: post)
    (accept : e.1.accepts a bs[i].occurrences loc) :
    (s.install a i pre post e loc).LocationsLegal a := by
  rw [legal_iff] at old ⊢
  intro j
  by_cases same : i = j
  · subst j
    have v := old i
    rw [install_selected a loc eq]
    rw [eq] at v
    simp only [List.forall_mem_append, List.forall_mem_cons, List.forall_mem_map] at v ⊢
    refine ⟨fun z hz => legal_evict _ (v.1 z hz), ?_, fun z hz => legal_evict _ (v.2.2 z hz)⟩
    intro l hl
    obtain rfl := List.mem_singleton.mp hl
    exact accept
  · rw [install_other a loc j same, List.forall_mem_map]
    exact fun z hz => legal_evict _ (old j z hz)

private theorem survivors (a : AllocationTarget T) (inc : Occupant T)
    (os : List (Occurrence T ty)) (xs : List (SliceEntry T ty)) :
    (xs.map (evict a inc os)).filterMap (occupant os) =
      (xs.filterMap (occupant os)).filter (fun y => !inc.conflicts a y) := by
  induction xs with
  | nil => rfl
  | cons x xs ih =>
    simp only [List.map_cons, List.filterMap_cons, ih]
    unfold evict victim
    cases h : occupant os x with
    | none => simp [h]
    | some y =>
      cases hy : inc.conflicts a y
      · simp [hy, h]
      · simp [hy, occupant, setLocation]

private theorem insert_one {α β : Type} {xs : List α} {i : α} (mem : i ∈ xs)
    (nd : xs.Nodup) (f g : α → List β) (v : β)
    (here : (f i).Perm (v :: g i)) (rest : ∀ j, i ≠ j → f j = g j) :
    (xs.flatMap f).Perm (v :: xs.flatMap g) := by
  obtain ⟨l, r, rfl⟩ := List.mem_iff_append.mp mem
  have same (ys : List α) (absent : i ∉ ys) : ys.flatMap f = ys.flatMap g := by
    simp only [List.flatMap_def]
    apply congrArg List.flatten
    exact List.map_congr_left fun j hj => rest j (fun h => absent (h.symm ▸ hj))
  have left : i ∉ l := fun h => (List.nodup_append.mp nd).2.2 i h i (by simp) rfl
  have right := (List.nodup_cons.mp (List.nodup_append.mp nd).2.1).1
  simp only [List.flatMap_append, List.flatMap_cons, same l left, same r right]
  exact ((here.append_right _).append_left _).trans List.perm_middle

/-- Removing all conflicts is sufficient for preservation. This argument
    is independent of which priorities permit the update. -/
theorem install_occupants (a : AllocationTarget T) (loc : Location T bs[i].allocationType)
    (eq : s.entries i = pre ++ e :: post) (pending : e.1.location = none) :
    let inc := e.atLocation bs[i].occurrences loc
    (s.install a i pre post e loc).occupants.Perm
      (inc :: s.occupants.filter fun y => !inc.conflicts a y) := by
  let inc := e.atLocation bs[i].occurrences loc
  let atBundle := fun (u : Assignment bs) (j : Fin bs.size) =>
    (u.entries j).filterMap (occupant bs[j].occurrences)
  change ((List.finRange bs.size).flatMap (atBundle (s.install a i pre post e loc))).Perm
    (inc :: ((List.finRange bs.size).flatMap (atBundle s)).filter _)
  rw [List.filter_flatMap]
  apply insert_one (List.mem_finRange i) (List.nodup_finRange _)
  · simp only [atBundle, install_selected a loc eq, eq, List.filterMap_append,
      List.filterMap_cons, survivors]
    have empty : occupant bs[i].occurrences e = none := by simp [occupant, pending]
    have new : occupant bs[i].occurrences (e.setLocation (some loc)) = some inc := rfl
    simp only [empty, new, List.filter_append]
    exact List.perm_middle
  · intro j ne
    simp only [atBundle, install_other a loc j ne, survivors]

private theorem conflicts_symm {scratch : Scratch T} (laws : TargetLaws a scratch)
    (x y : Occupant T) (h : x.conflicts a y = true) : y.conflicts a x = true := by
  obtain ⟨loc, time⟩ := Bool.and_eq_true _ _ |>.mp h
  refine (Bool.and_eq_true _ _).mpr ⟨?_, ?_⟩
  · cases hx : x.location <;> cases hy : y.location <;>
      simp [Location.interferes, hx, hy] at loc ⊢
    · exact laws.symm _ _ loc
    · exact loc.symm
  · obtain ⟨u, hu, other⟩ := List.any_eq_true.mp time
    obtain ⟨v, hv, hit⟩ := List.any_eq_true.mp other
    exact List.any_eq_true.mpr ⟨v, hv, List.any_eq_true.mpr ⟨u, hu, by
      simpa only [Interval.overlaps, Nat.max_comm v.start, Nat.min_comm v.stop] using hit⟩⟩

theorem install_preserves_valid {scratch : Scratch T} (laws : TargetLaws a scratch)
    (valid : s.Valid a) (eq : s.entries i = pre ++ e :: post) (pending : e.1.location = none)
    (accept : e.1.accepts a bs[i].occurrences loc) :
    (s.install a i pre post e loc).Valid a := by
  refine ⟨fun j => same_partition (install_shape a loc eq j) (valid.1 j),
    install_legal valid.2.1 eq accept, ?_⟩
  have symmetric : ∀ {x y : Occupant T}, x.conflicts a y = false → y.conflicts a x = false := by
    intro x y no
    cases h : y.conflicts a x with
    | false => rfl
    | true => exact absurd (conflicts_symm laws y x h) (by simp [no])
  apply ((install_occupants a loc eq pending).pairwise_iff
    (R := fun x y => x.conflicts a y = false) symmetric).mpr
  refine List.pairwise_cons.mpr ⟨?_, valid.2.2.filter _⟩
  intro y mem
  simpa using (List.mem_filter.mp mem).2

theorem place_preserves_valid {scratch : Scratch T} (laws : TargetLaws a scratch)
    (valid : s.Valid a) (step : s.place a w i n loc = some t) : t.Valid a := by
  obtain ⟨_, _, _, _, eq, pending, accept, _, rfl⟩ := place_parts step
  exact install_preserves_valid laws valid eq pending accept

end Assignment
end CloverJIT.Allocation
