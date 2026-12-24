import CloverJIT.Allocation.RunSuppliers
import CloverJIT.Allocation.PublicationProofs

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {a : AllocationTarget T}
  {b : Bundle T} {out : Option Position}

-- The next definition closes the current run. Until then, its end can only grow.
private theorem scan_keeps_origin (r : Run) (xs : List (Occurrence T ty)) :
    ∃ t ∈ Run.scan out r xs, t.origin = r.origin ∧ r.stop ≤ t.stop := by
  induction xs generalizing r with
  | nil => exact ⟨_, List.mem_cons_self, rfl, Nat.le_max_left _ _⟩
  | cons o xs ih =>
    rw [Run.scan]
    cases o.kind with
    | defn => exact ⟨r, List.mem_cons_self, rfl, Nat.le_refl _⟩
    | use =>
      obtain ⟨t, mem, org, le⟩ := ih (r.extend o.minimumCoverage.stop)
      exact ⟨t, mem, org, Nat.le_trans (Nat.le_max_left _ _) le⟩

private theorem scan_use (os : List (Occurrence T ty)) (x : Slice T ty)
    (r : Run) (xs : List (Occurrence T ty)) {j : Nat} {u : Occurrence T ty}
    (atJ : xs[j]? = some u) (use : u.kind = .use) :
    ∃ t ∈ Run.scan out r xs, u.position < t.stop ∧
      t.supplier os x = (xs.take j).foldl (fun prior o => match o.kind with
        | .defn => some (o.anchor, o.position)
        | .use => prior) (r.supplier os x) := by
  induction xs generalizing r j with
  | nil => simp at atJ
  | cons o xs ih =>
    cases j with
    | zero =>
      simp only [List.getElem?_cons_zero, Option.some.injEq] at atJ
      subst o
      simp only [Run.scan, use, List.take_zero, List.foldl_nil]
      obtain ⟨t, mem, org, le⟩ := scan_keeps_origin (out := out) (r.extend u.minimumCoverage.stop) xs
      refine ⟨t, mem, ?_, by simp [Run.supplier, org, Run.extend]⟩
      simp only [Run.extend, Occurrence.minimumCoverage, use] at le
      exact Nat.le_trans (Nat.le_max_right _ _) le
    | succ j =>
      rw [List.getElem?_cons_succ] at atJ
      cases hk : o.kind with
      | use =>
        simp only [Run.scan, hk, List.take_succ_cons, List.foldl_cons]
        exact ih (r.extend o.minimumCoverage.stop) atJ
      | defn =>
        obtain ⟨t, mem, lt, eq⟩ := ih (Run.defined o) atJ
        simp only [Run.scan, hk, List.take_succ_cons, List.foldl_cons]
        exact ⟨t, .tail _ mem, lt, eq⟩

/-- The run containing a use remembers the last definition before its bundle
    index, even when the slice begins in the middle of the live range. -/
theorem ValidPartition.use_run {ss : List (Slice T b.allocationType)}
    {x : Slice T b.allocationType} (h : ValidPartition b ss)
    (mem : (x, out) ∈ Slice.withOutgoing ss) {k : Nat} {u : Occurrence T b.allocationType}
    (owns : x.beginIdx ≤ k ∧ k < x.endIdx) (atK : b.occurrences[k]? = some u)
    (use : u.kind = .use) {key : OccurrenceAnchor} {q : Position}
    (sup : supplyingDefinition b.occurrences k = some (key, q)) (prior : q < u.position) :
    u ∈ x.selected b.occurrences ∧ ∃ r ∈ x.runs b.occurrences out,
      r.availableAfter u.position ∧ r.supplier b.occurrences x = some (key, q) := by
  let j := k - x.beginIdx
  have lt : j < x.endIdx - x.beginIdx := by unfold j; omega
  have atJ : (x.selected b.occurrences)[j]? = some u := by
    rw [Slice.selected, List.getElem?_take, ite_eq_left lt, List.getElem?_drop,
      Nat.add_sub_of_le owns.1, atK]
  have hu := List.mem_of_getElem? atJ
  have cut : b.occurrences.take k =
      b.occurrences.take x.beginIdx ++ (x.selected b.occurrences).take j := by
    rw [Slice.selected, List.take_take, Nat.min_eq_left (Nat.le_of_lt lt), ← take_sum, Nat.add_sub_of_le owns.1]
  have found : ∃ r ∈ x.runs b.occurrences out,
      u.position < r.stop ∧ r.supplier b.occurrences x = supplyingDefinition b.occurrences k := by
    unfold supplyingDefinition
    rw [cut, List.foldl_append]
    unfold Slice.runs
    cases inc : x.incoming with
    | some p => exact scan_use _ _ ⟨.incoming p, p⟩ _ atJ use
    | none =>
      have first := h.firstGroup mem
      cases xs : x.selected b.occurrences with
      | nil => simp [xs] at hu
      | cons d rest =>
        simp [xs, inc] at first
        rw [xs] at atJ
        cases ej : j with
        | zero => simp [ej] at atJ; simp [← atJ, first] at use
        | succ j =>
          simp only [List.take_succ_cons, List.foldl_cons, first]
          exact scan_use _ _ (Run.defined d) rest (by simpa [ej] using atJ) use
  obtain ⟨r, hr, stop, supply⟩ := found
  rw [sup] at supply
  refine ⟨hu, r, hr, ?_, supply⟩
  cases org : r.origin with
  | definition anchor pos =>
    simp [Run.supplier, org] at supply
    exact ⟨by simpa [org, Origin.start, supply.2] using (Nat.le_of_lt prior), stop,
      .inl (by simpa [org, Origin.start, supply.2] using prior)⟩
  | incoming p =>
    have inc := h.incoming_origin mem hr org
    have le := (List.pairwise_append.mp (h.member_bounds mem).2).2.2 p
      (by simp [inc]) _ (List.mem_map_of_mem (f := Occurrence.orderPosition) hu)
    simp only [Occurrence.orderPosition, use, early] at le
    simp only [Run.availableAfter, org, Origin.start, Origin.incoming.injEq]
    have bound := Nat.le_trans le (Nat.sub_le _ _)
    exact ⟨bound, stop, Nat.lt_or_eq_of_le bound⟩

/-- Packing preserves each definition followed by its uses as a contiguous
    group. Definitions in earlier groups cannot supply this use. -/
theorem Bundle.containsGroup.use_supplier {range : LiveRange T}
    (group : b.containsGroup range) (wf : WellFormedRange a range)
    {u : Occurrence T range.allocationType} (hu : u ∈ range.occurrences)
    (use : u.kind = .use) :
    ∃ d, range.occurrences.head? = some d ∧ d.position < u.position ∧
      ∃ k, ∃ v : Occurrence T b.allocationType, b.occurrences[k]? = some v ∧
        v.anchor = u.anchor ∧ v.position = u.position ∧ v.kind = .use ∧
        supplyingDefinition b.occurrences k = some (d.anchor, d.position) := by
  obtain ⟨t, os⟩ := range
  obtain ⟨same, pre, post, eq, _⟩ := group
  change b.allocationType = t at same
  subst t
  cases os with
  | nil => contradiction
  | cons d uses =>
    change ValidGroup a d uses at wf
    obtain ⟨defn, _, _, valid, _⟩ := wf
    rcases List.mem_cons.mp hu with same | hu
    · exact absurd (congrArg Occurrence.kind same) (by simp [defn, use])
    have timing := (valid u hu).2.2
    refine ⟨d, rfl, Nat.lt_of_lt_of_le (lt_next _) (Nat.le_trans timing (early_le _)), ?_⟩
    obtain ⟨left, right, split, leftEq, _⟩ := List.map_eq_append_iff.mp eq
    obtain ⟨before, body, l, _, bodyEq⟩ := List.map_eq_append_iff.mp leftEq
    have bodyDef : body = d :: uses :=
      (List.map_inj_right (fun x y h => by simpa using h)).mp bodyEq
    obtain ⟨prior, rest, usesEq⟩ := List.append_of_mem hu
    let front := before ++ d :: prior
    have all : b.occurrences = front ++ u :: (rest ++ right) := by
      simp [split, l, bodyDef, usesEq, front]
    refine ⟨front.length, u, ?_, rfl, rfl, use, ?_⟩
    · rw [all, List.getElem?_append_right (Nat.le_refl _)]
      simp
    unfold supplyingDefinition
    rw [all, List.take_left]
    simp only [front, List.foldl_append, List.foldl_cons, defn]
    have onlyUses : ∀ o ∈ prior, o.kind = .use := by
      intro o ho
      exact (valid o (usesEq ▸ List.mem_append_left _ ho)).1
    clear all usesEq
    induction prior with
    | nil => rfl
    | cons o xs ih =>
      rw [List.foldl_cons, (List.forall_mem_cons.mp onlyUses).1]
      exact ih (List.forall_mem_cons.mp onlyUses).2

variable {bs : Array (Bundle T)} {s : Assignment bs} {scan : LiveRangeScan T}
  {frame : FrameLayout T} {V : Type} {expected : T.AllocationType → OccurrenceAnchor → V}
  {physical : AnyStorage T → V}

/-- Agreement after transfers at the use position gives the value of the
    original scanned definition at the location published for the use. -/
theorem Assignment.use_observes_definition (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned) (done : s.Complete)
    {range : LiveRange T} (hr : range ∈ scan.liveRanges)
    {u : Occurrence T range.allocationType} (hu : u ∈ range.occurrences)
    (use : u.kind = .use) (agree : s.Agrees frame expected physical (Run.availableAfter u.position)) :
    ∃ d, range.occurrences.head? = some d ∧
      ∃ loc : PhysicalLocation T, loc.1 = range.allocationType ∧
        (s.occurrenceAssignments frame).lookup u.anchor = some loc ∧
        physical (.program loc.2.storage) = expected range.allocationType d.anchor := by
  obtain ⟨b, hb, group⟩ := packed.groups range hr
  obtain ⟨n, hn, rfl⟩ := Array.getElem_of_mem hb
  let i : Fin bs.size := ⟨n, hn⟩
  obtain ⟨d, head, prior, k, v, atK, anchor, pos, kind, sup⟩ :=
    Bundle.containsGroup.use_supplier group (wf.1 _ hr) hu use
  obtain ⟨hk, _⟩ := List.getElem?_eq_some_iff.mp atK
  have owners := (part i).uniqueOwner ⟨k, hk⟩
  obtain ⟨x, hx⟩ := List.exists_mem_of_length_pos (Nat.lt_of_lt_of_eq Nat.zero_lt_one owners.symm)
  obtain ⟨member, owns⟩ := List.mem_filter.mp hx
  obtain ⟨loc, assigned⟩ := Option.isSome_iff_exists.mp (complete_iff.mp done i x member)
  have pairs := member
  rw [← SliceEntry.fst_entries (s.slices i)] at pairs
  obtain ⟨⟨y, out⟩, mem, eq⟩ := List.mem_map.mp pairs
  change y = x at eq
  subst y
  obtain ⟨selected, r, run, avail, supply⟩ := (part i).use_run mem (of_decide_eq_true owns)
    atK kind sup (by rw [pos]; exact prior)
  have lookup := lookup_occurrence done part packed member selected assigned frame
  rw [anchor] at lookup
  rw [pos] at avail
  have read := agree i x out mem loc assigned r run avail _ _ supply
  refine ⟨d, head, ?_⟩
  exact ⟨⟨bs[i].allocationType, loc.project frame⟩, group.1, lookup,
    read.trans (congrArg (fun ty => expected ty d.anchor) group.1)⟩

end CloverJIT.Allocation
