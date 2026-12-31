import CloverJIT.Allocation.IndexBound
import CloverJIT.Allocation.EntryOrigins

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {b : Bundle T}

/-- Count covered positions by their exclusive ends. Different live ranges
    can cover the same position, so include the defining anchor. -/
private abbrev Key := OccurrenceAnchor × Position

private def keys (r : LiveRange T) : List Key :=
  match r.occurrences.head? with
  | none => []
  | some d =>
    let i := PackingBundle.interval r
    (List.range' (i.start + 1) i.length).map (d.anchor, ·)

private theorem incoming_keys (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (hb : b ∈ bs) {ss : List (Slice T b.allocationType)} (part : ValidPartition b ss)
    {x : Slice T b.allocationType} (hx : x ∈ ss) {p : Position} (inc : x.incoming = some p) :
    ∃ d ∈ b.occurrences.map Occurrence.anchor,
      (d, p) ∈ scan.liveRanges.flatMap keys ∧ (d, p + 1) ∈ scan.liveRanges.flatMap keys := by
  obtain ⟨_, d, u, _, hd, _, atK, use, lo, hi, supplier, _⟩ :=
    part.splitSource (packed.valid _ hb) hx inc
  obtain ⟨r, hr, o, ho, cov, first, head, sup⟩ := PackingCorrect.packed_use wf packed hb atK use
  obtain ⟨anchor, pos⟩ := Prod.mk.inj (Option.some.inj (supplier.symm.trans sup))
  obtain ⟨i, hit, _, covers⟩ := (wf.1 r hr).coverage
  rw [pos] at lo
  have left := Nat.lt_of_le_of_lt
    (Nat.le_trans (covers first (List.mem_of_mem_head? head)).1 first.minimumCoverage_contains.1)
    (Nat.lt_of_lt_of_le (lt_next _) lo)
  have stop := (covers o ho).2
  rw [cov] at stop
  have right := Nat.lt_of_lt_of_le (Nat.lt_of_le_of_lt (Nat.le_trans hi (early_le _))
    u.minimumCoverage_contains.2) stop
  refine ⟨d.anchor, List.mem_map_of_mem (List.mem_of_mem_take hd), ?_⟩
  rw [anchor]
  constructor <;> apply List.mem_flatMap.mpr <;> refine ⟨r, hr, ?_⟩ <;>
    simp [keys, head, PackingBundle.interval, hit, List.mem_range', Interval.length]
  · exact ⟨p - (i.start + 1), by omega, by omega⟩
  · exact ⟨p - i.start, by omega, by omega⟩

/-- A nonempty slice spends an occurrence. An empty slice spends the two
    positions straddling its incoming point, before any later empty slice. -/
private theorem suffix_keys {ss xs : List (Slice T b.allocationType)}
    (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (hb : b ∈ bs) (part : ValidPartition b ss)
    {lo p : Nat} (sub : xs ⊆ ss)
    (indices : lo :: xs.map Slice.endIdx = xs.map Slice.beginIdx ++ [b.occurrences.length])
    (bounds : ∀ x ∈ xs, x.beginIdx ≤ x.endIdx ∧ ∀ q ∈ x.incoming.toList, q % 2 = 0)
    (ends : ∀ e ∈ Slice.withOutgoing xs, Slice.endpoints b.occurrences e.1 e.2 = true)
    (sorted : (xs.flatMap (Slice.positions b.occurrences)).Pairwise (· ≤ ·))
    (lower : ∀ q ∈ xs.flatMap (Slice.positions b.occurrences), p ≤ q) :
    ∃ ks : List Key, ks.Nodup ∧ ks ⊆ scan.liveRanges.flatMap keys ∧
      (∀ k ∈ ks, k.1 ∈ b.occurrences.map Occurrence.anchor ∧ p ≤ k.2) ∧
      2 * (xs.length + lo) ≤ 2 * b.occurrences.length + ks.length := by
  induction xs generalizing lo p with
  | nil =>
    simp at indices
    exact ⟨[], by simp [indices]⟩
  | cons x xs ih =>
    simp only [List.map_cons, List.cons_append, List.cons.injEq] at indices
    obtain ⟨rfl, indices⟩ := indices
    have tailSub : xs ⊆ ss := fun _ m => sub (List.mem_cons_of_mem _ m)
    rw [Slice.withOutgoing, List.forall_mem_cons] at ends
    obtain ⟨hx, ends⟩ := ends
    rw [List.flatMap_cons, List.forall_mem_append] at lower
    rw [List.flatMap_cons, List.pairwise_append] at sorted
    have ⟨le, even⟩ := bounds x (by simp)
    have rest := (List.forall_mem_cons.mp bounds).2
    simp only [Slice.endpoints] at hx
    rw [List.length_cons]
    by_cases empty : x.beginIdx = x.endIdx
    · simp only [empty, ite_true, Bool.and_eq_true] at hx
      obtain ⟨r, hr⟩ := Option.isSome_iff_exists.mp hx.1
      obtain ⟨q, hq⟩ := Option.isSome_iff_exists.mp hx.2
      unfold Slice.outgoing at hq
      split at hq
      · contradiction
      rename_i diff
      have mem : r ∈ x.positions b.occurrences := by simp [Slice.positions, hr]
      have hpr := lower.1 r mem
      have er := even r (by simp [hr])
      cases xs with
      | nil => contradiction
      | cons y ys =>
        change y.incoming = some q at hq
        have eq := (rest y (by simp)).2 q (by simp [hq])
        have mq : q ∈ y.positions b.occurrences := by simp [Slice.positions, hq]
        have lt := Nat.lt_of_le_of_ne (sorted.2.2 r mem q
          (List.mem_append_left _ mq)) (fun e => diff (hr.trans ((congrArg some e).trans hq.symm)))
        have tail := ih (p := q) tailSub indices rest ends sorted.2.1 (by
          have h := sorted.2.1
          simp only [List.flatMap_cons, Slice.positions, hq, Option.toList_some,
            List.cons_append, List.nil_append, List.pairwise_cons] at h ⊢
          exact List.forall_mem_cons.mpr ⟨Nat.le_refl _, h.1⟩)
        obtain ⟨ks, nd, inside, later, count⟩ := tail
        obtain ⟨d, hd, one, two⟩ := incoming_keys wf packed hb part (sub (by simp)) hr
        have gap : r + 1 < q := Nat.lt_of_le_of_ne lt (by
          intro same
          rw [← same, Nat.add_mod, er] at eq
          contradiction)
        refine ⟨(d, r) :: (d, r + 1) :: ks, ?_, ?_, ?_, ?_⟩
        · simp only [List.nodup_cons, List.mem_cons, nd, and_true]
          have absent : ∀ t < q, (d,t) ∉ ks := fun t ht m => Nat.not_le.mpr ht (later _ m).2
          simp [absent _ lt, absent _ gap]
        · exact List.cons_subset.mpr ⟨one, List.cons_subset.mpr ⟨two, inside⟩⟩
        · simp only [List.forall_mem_cons]
          exact ⟨⟨hd, hpr⟩, ⟨hd, by omega⟩, fun k m =>
            ⟨(later k m).1, by have := (later k m).2; omega⟩⟩
        · simp only [List.length_cons] at count ⊢; omega
    · obtain ⟨ks, nd, inside, later, count⟩ := ih tailSub indices rest ends sorted.2.1 lower.2
      exact ⟨ks, nd, inside, later, by omega⟩

private theorem scan_budget (rs : List (LiveRange T)) :
    2 * (rs.flatMap LiveRange.entries).length + (rs.flatMap keys).length ≤
      (rs.map fun r => 2 * r.occurrences.length + (PackingBundle.interval r).length).sum := by
  induction rs with
  | nil => simp
  | cons r rs ih =>
    rw [List.flatMap_cons, List.flatMap_cons, List.length_append, List.length_append,
      List.map_cons, List.sum_cons]
    have bound : (keys r).length ≤ (PackingBundle.interval r).length := by
      unfold keys
      split <;> simp
    simp only [LiveRange.entries, List.length_map] at *
    omega

/-- Twice the active count bounds append-only storage. Starting with one
    slice per bundle, each split adds one active slice and appends two IDs. -/
theorem Assignment.Partitioned.indexBound (part : s.Partitioned)
    (wf : WellFormed a scan) (packed : PackingCorrect a scan bs) :
    2 * ((List.finRange bs.size).map fun i => (s.slices i).length).sum ≤ scan.indexBound := by
  have localBound (i : Fin bs.size) :=
    suffix_keys wf packed (Array.getElem_mem i.isLt) (part i) (p := 0)
      (List.Subset.refl _) (part i).2.1 (part i).2.2.2.1 (part i).2.2.2.2.1
      (part i).2.2.2.2.2 (fun _ _ => Nat.zero_le _)
  have count (is : List (Fin bs.size)) (distinct : is.Nodup) :
      ∃ ks : List Key, ks.Nodup ∧ ks ⊆ scan.liveRanges.flatMap keys ∧
        (∀ k ∈ ks, ∃ i ∈ is, k.1 ∈ bs[i].occurrences.map Occurrence.anchor) ∧
        2 * (is.map fun i => (s.slices i).length).sum ≤
          2 * ((is.map fun i => bs[i]).flatMap Bundle.entries).length + ks.length := by
    induction is with
    | nil => exact ⟨[], by simp⟩
    | cons i is ih =>
      obtain ⟨ne, rest⟩ := List.nodup_cons.mp distinct
      obtain ⟨left, nd, inside, here, current⟩ := localBound i
      obtain ⟨right, nd', inside', later, tail⟩ := ih rest
      refine ⟨left ++ right, ?_, List.append_subset.mpr ⟨inside, inside'⟩, ?_, ?_⟩
      · apply List.pairwise_append.mpr
        refine ⟨nd, nd', ?_⟩
        intro k hk l hl eq
        subst l
        obtain ⟨j, hj, mem⟩ := later k hl
        have unique := packed.unique
        simp only [Bundle.entries, List.map_flatMap, List.map_map, Function.comp_def] at unique
        have same : i = j := Fin.ext (Assignment.same_index unique
          (show bs.toList[i.val]? = some bs[i] by simp)
          (show bs.toList[j.val]? = some bs[j] by simp) (here k hk).1 mem)
        exact ne (same.symm ▸ hj)
      · intro k hk
        rcases List.mem_append.mp hk with h | h
        · exact ⟨i, by simp, (here k h).1⟩
        · obtain ⟨j, hj, mem⟩ := later k h
          exact ⟨j, List.mem_cons_of_mem _ hj, mem⟩
      · rw [List.map_cons, List.sum_cons, List.map_cons, List.flatMap_cons, List.length_append,
          List.length_append]
        simp only [Bundle.entries, List.length_map] at tail ⊢
        change 2 * ((s.slices i).length + 0) ≤ 2 * bs[i].occurrences.length + left.length at current
        omega
  let js := List.finRange bs.size
  have rows : (js.map fun i => bs[i]) = bs.toList := by
    apply List.ext_getElem (by simp [js])
    intro i hi hj
    unfold js
    rw [List.getElem_map, List.getElem_finRange, Array.getElem_toList]
    rfl
  obtain ⟨_, nd, inside, _, total⟩ := count js (List.nodup_finRange _)
  have budget := nd.length_le_of_subset inside
  rw [rows, packed.conserved.length_eq] at total
  apply Nat.le_trans _ (scan_budget scan.liveRanges)
  exact Nat.le_trans total (Nat.add_le_add_left budget _)

end CloverJIT.Allocation
