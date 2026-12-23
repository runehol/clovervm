import CloverJIT.Allocation.Packing
import CloverJIT.Allocation.ProblemProofs

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T}

namespace PackingBundle

structure Valid (a : AllocationTarget T) (b : PackingBundle T) : Prop where
  nonempty : b.ranges ≠ []
  ranges : ∀ r ∈ b.ranges, WellFormedRange a r
  sorted : b.ranges.Pairwise before

theorem promote_valid {r : LiveRange T} (h : WellFormedRange a r) :
    Valid a (promote r) := by
  constructor <;> simp [promote, h]

private theorem positive {r : LiveRange T} (h : WellFormedRange a r) :
    (interval r).start < (interval r).stop := by
  obtain ⟨i, hi, pos, _⟩ := h.coverage
  simp [interval, hi]
  exact Nat.lt_of_sub_pos pos

private theorem ordered_iff {rs : List (LiveRange T)}
    (wf : ∀ r ∈ rs, WellFormedRange a r) :
    ordered rs = true ↔ rs.Pairwise before := by
  induction rs with
  | nil => simp [ordered]
  | cons x xs ih =>
    cases xs with
    | nil => simp [ordered]
    | cons y ys =>
      have tail := ih (fun r h => wf r (.tail _ h))
      rw [ordered, Bool.and_eq_true, decide_eq_true_eq, tail, List.pairwise_cons (a := x)]
      constructor
      · rintro ⟨xy, sorted⟩
        refine ⟨?_, sorted⟩
        intro z hz
        rcases List.mem_cons.mp hz with rfl | h
        · exact xy
        have yz := (List.pairwise_cons.mp sorted).1 z h
        exact Nat.le_trans xy (Nat.le_trans (Nat.le_of_lt (positive (wf y (by simp)))) yz)
      · exact fun h => ⟨h.1 y (by simp), h.2⟩

variable {x y z : PackingBundle T}

private theorem merged_wf (hx : Valid a x) (hy : Valid a y) :
    ∀ r ∈ mergedRanges x y, WellFormedRange a r := by
  intro r hr
  rcases List.mem_append.mp ((mergedRanges_perm x y).mem_iff.mp hr) with h | h
  · exact hx.ranges r h
  · exact hy.ranges r h

theorem merge_preserves (hx : Valid a x) (hy : Valid a y) (h : x.merge y = some z) :
    Valid a z ∧ z.ranges.Perm (x.ranges ++ y.ranges) := by
  unfold merge at h
  split at h <;> try contradiction
  dsimp only at h
  split at h <;> try contradiction
  rename_i sorted
  cases h
  have perm := mergedRanges_perm x y
  have wf := merged_wf hx hy
  refine ⟨⟨?_, wf, (ordered_iff wf).mp sorted⟩, perm⟩
  intro empty
  have len := perm.length_eq
  change mergedRanges x y = [] at empty
  simp [empty] at len
  exact hx.nonempty (List.length_eq_zero_iff.mp (by omega))

/-- Compatibility depends only on type and physical coverage. The hull
    of a bundle would incorrectly reject a range that fits in a gap. -/
abbrev Compatible (x y : PackingBundle T) : Prop :=
  x.allocationType = y.allocationType ∧
    ∀ r ∈ x.ranges, ∀ s ∈ y.ranges, ¬ (interval r).overlaps (interval s)

private theorem start_eq (r : LiveRange T) : start r = (interval r).start := by
  cases e : r.occurrences <;> simp [start, interval, LiveRange.coverage, e]

private theorem Valid.by_start (h : Valid a x) :
    x.ranges.Pairwise (fun r s => byStart r s = true) := by
  apply h.sorted.imp_of_mem
  intro r s hr _ hrs
  simp only [byStart, start_eq, decide_eq_true_eq]
  exact Nat.le_trans (Nat.le_of_lt (positive (h.ranges r hr))) hrs

private theorem Valid.disjoint (h : Valid a x) :
    x.ranges.Pairwise (fun r s => ¬ (interval r).overlaps (interval s)) := by
  apply h.sorted.imp
  intro r s hrs
  simp only [before, Interval.overlaps, Position] at *
  omega

theorem merge_iff (hx : Valid a x) (hy : Valid a y) :
    (∃ z, x.merge y = some z) ↔ Compatible x y := by
  have symm : ∀ {r s : LiveRange T}, ¬ (interval r).overlaps (interval s) →
      ¬ (interval s).overlaps (interval r) := by
    intro r s
    simp only [Interval.overlaps, Position]
    omega
  constructor
  · rintro ⟨b, hb⟩
    obtain ⟨valid, perm⟩ := merge_preserves hx hy hb
    refine ⟨?_, (List.pairwise_append.mp ((perm.pairwise_iff symm).mp valid.disjoint)).2.2⟩
    by_cases eq : x.allocationType = y.allocationType
    · exact eq
    · simp [merge, eq] at hb
  · rintro ⟨eq, apart⟩
    have perm := mergedRanges_perm x y
    have disjoint := (perm.pairwise_iff symm).mpr
      (List.pairwise_append.mpr ⟨hx.disjoint, hy.disjoint, apart⟩)
    have sorted := List.pairwise_merge (le := @byStart T)
      (by simp [byStart, Position]; intros; omega)
      (by simp [byStart, Position]; intros; omega) _ _ hx.by_start hy.by_start
    have wf := merged_wf hx hy
    have ok : ordered (mergedRanges x y) = true := by
      apply (ordered_iff wf).mpr
      apply (sorted.and disjoint).imp_of_mem
      intro r s hr hs h
      have pos := positive (wf r hr)
      have pos' := positive (wf s hs)
      simp only [byStart, start_eq, decide_eq_true_eq, before, Interval.overlaps, Position] at *
      omega
    simp [merge, eq, ok]

end PackingBundle

/-- Only the partition of whole ranges changes. -/
structure PackingInvariant (a : AllocationTarget T) (s : LiveRangeScan T)
    (bs : List (PackingBundle T)) : Prop where
  valid : ∀ b ∈ bs, b.Valid a
  conserved : (bs.flatMap PackingBundle.ranges).Perm s.liveRanges

variable {s : LiveRangeScan T} {bs : List (PackingBundle T)}

theorem initial_packing (h : WellFormed a s) :
    PackingInvariant a s (s.liveRanges.map PackingBundle.promote) := by
  constructor
  · intro b hb
    obtain ⟨r, hr, rfl⟩ := List.mem_map.mp hb
    exact PackingBundle.promote_valid (h.1 r hr)
  · simp [List.flatMap_map, PackingBundle.promote]

private theorem extract_perm {anchor : OccurrenceAnchor} {x : PackingBundle T}
    {rest : List (PackingBundle T)} (h : PackingBundle.extract anchor bs = some (x, rest)) :
    (x :: rest).Perm bs := by
  induction bs generalizing rest with
  | nil => simp [PackingBundle.extract] at h
  | cons b tail ih =>
    rw [PackingBundle.extract] at h
    split at h
    · cases h; exact .refl _
    · cases e : PackingBundle.extract anchor tail with
      | none => simp [e] at h
      | some pair =>
        obtain ⟨owner, others⟩ := pair
        simp [e] at h
        obtain ⟨rfl, rfl⟩ := h
        exact (List.Perm.swap _ _ _).trans ((ih e).cons b)

theorem PackingInvariant.step (h : PackingInvariant a s bs) (req : MergeRequest) :
    PackingInvariant a s (tryMerge bs req) := by
  unfold tryMerge
  split <;> try exact h
  rename_i x rest hx
  split <;> try exact h
  rename_i y others hy
  split <;> try exact h
  rename_i z hz
  have perm := ((extract_perm hy).cons x).trans (extract_perm hx)
  have good : ∀ b ∈ x :: y :: others, PackingBundle.Valid a b :=
    fun b hb => h.valid b (perm.mem_iff.mp hb)
  obtain ⟨vz, ranges⟩ := PackingBundle.merge_preserves (good x (by simp)) (good y (by simp)) hz
  constructor
  · intro b hb
    rcases List.mem_cons.mp hb with rfl | hb
    · exact vz
    · exact good _ (.tail _ (.tail _ hb))
  · apply List.Perm.trans _ ((perm.flatMap_right _).trans h.conserved)
    simp only [List.flatMap_cons, ← List.append_assoc]
    exact ranges.append_right _

theorem PackingInvariant.run (h : PackingInvariant a s bs) (requests : List MergeRequest) :
    PackingInvariant a s (requests.foldl tryMerge bs) := by
  induction requests generalizing bs with
  | nil => exact h
  | cons req rest ih => exact ih (h.step req)

/-- Compare occurrences from different bundles without erasing any fields. -/
abbrev Entry (T : Target) := (t : T.AllocationType) × Occurrence T t

def LiveRange.entries (r : LiveRange T) : List (Entry T) :=
  r.occurrences.map fun o => ⟨r.allocationType, o⟩

def Bundle.entries (b : Bundle T) : List (Entry T) :=
  b.occurrences.map fun o => ⟨b.allocationType, o⟩

private theorem cast_entries (r : LiveRange T) (t : T.AllocationType)
    (eq : r.allocationType = t) :
    (eq ▸ r.occurrences : List (Occurrence T t)).map (fun o => (⟨t, o⟩ : Entry T)) = r.entries := by
  subst t
  rfl

theorem PackingBundle.finalize_entries (p : PackingBundle T) :
    p.finalize.entries = p.ranges.flatMap LiveRange.entries := by
  unfold finalize Bundle.entries
  rw [List.map_flatMap]
  simp only [cast_entries, List.flatMap_def, List.attach_map_val]

/-- The grouping is a proof witness only. No range boundaries survive in a bundle. -/
def WellFormedBundle (a : AllocationTarget T) (b : Bundle T) : Prop :=
  ∃ p : PackingBundle T, p.Valid a ∧ b.entries = p.ranges.flatMap LiveRange.entries ∧
    b.allocationType = p.allocationType

theorem WellFormedBundle.occurrence_valid {b : Bundle T} (wf : WellFormedBundle a b)
    {o : Occurrence T b.allocationType} (mem : o ∈ b.occurrences) : o.valid a := by
  obtain ⟨p, good, entries, _⟩ := wf
  have all : ∀ e ∈ b.entries, e.snd.valid a = true := by
    rw [entries]
    intro e he
    obtain ⟨r, hr, h⟩ := List.mem_flatMap.mp he
    obtain ⟨u, hu, rfl⟩ := List.mem_map.mp h
    obtain ⟨d, uses, eq, _, hd, _, hs, _⟩ := (good.ranges r hr).decompose
    rw [eq] at hu
    rcases List.mem_cons.mp hu with rfl | hu
    · exact hd
    · exact (hs u hu).2.1
  exact all ⟨_, o⟩ (List.mem_map_of_mem mem)

private theorem begins_with_def {rs : List (LiveRange T)}
    (wf : ∀ r ∈ rs, WellFormedRange a r) (hn : rs ≠ []) :
    ∃ d tail, rs.flatMap LiveRange.entries = d :: tail ∧ d.snd.kind = .defn := by
  cases rs with
  | nil => contradiction
  | cons r rs =>
    obtain ⟨d, uses, eq, hd, _⟩ := (wf r (by simp)).decompose
    simp [LiveRange.entries, eq, hd]

theorem WellFormedBundle.leadingDefinition {b : Bundle T} (h : WellFormedBundle a b) :
    ∃ d tail, b.occurrences = d :: tail ∧ d.kind = .defn := by
  obtain ⟨p, valid, eq, _⟩ := h
  obtain ⟨d, tail, e, hd⟩ := begins_with_def valid.ranges valid.nonempty
  cases os : b.occurrences with
  | nil => simp [Bundle.entries, os, e] at eq
  | cons x xs =>
    simp [Bundle.entries, os, e] at eq
    rw [← eq.1] at hd
    exact ⟨x, xs, rfl, hd⟩

theorem WellFormedBundle.nonempty {b : Bundle T} (h : WellFormedBundle a b) :
    b.occurrences ≠ [] := by
  obtain ⟨_, _, e, _⟩ := h.leadingDefinition
  simp [e]

/-- Each original group occurs intact. Its last use cannot pick up another
    group's uses because any following group begins with a definition. -/
def Bundle.containsGroup (b : Bundle T) (r : LiveRange T) : Prop :=
  b.allocationType = r.allocationType ∧
    ∃ pre post, b.entries = pre ++ r.entries ++ post ∧
      (post = [] ∨ ∃ d tail, post = d :: tail ∧ d.snd.kind = .defn)

theorem PackingBundle.Valid.containsGroup {p : PackingBundle T}
    (h : p.Valid a) {r : LiveRange T} (hr : r ∈ p.ranges) :
    p.finalize.containsGroup r := by
  obtain ⟨pre, post, eq⟩ := List.append_of_mem hr
  refine ⟨(p.uniform r hr).symm, pre.flatMap LiveRange.entries,
    post.flatMap LiveRange.entries, ?_, ?_⟩
  · simp [finalize_entries, eq]
  · cases post with
    | nil => exact .inl rfl
    | cons x xs =>
      right
      exact begins_with_def (a := a) (fun y hy => h.ranges y (by simp [eq, hy])) (by simp)

structure PackingCorrect (a : AllocationTarget T) (s : LiveRangeScan T)
    (bundles : Array (Bundle T)) : Prop where
  valid : ∀ b ∈ bundles, WellFormedBundle a b
  groups : ∀ r ∈ s.liveRanges, ∃ b ∈ bundles, b.containsGroup r
  conserved : (bundles.toList.flatMap Bundle.entries).Perm (s.liveRanges.flatMap LiveRange.entries)
  unique : ((bundles.toList.flatMap Bundle.entries).map (fun e => e.snd.anchor)).Nodup

theorem PackingInvariant.finalize (h : PackingInvariant a s bs) (wf : WellFormed a s) :
    PackingCorrect a s (bs.map PackingBundle.finalize).toArray := by
  have perm : ((bs.map PackingBundle.finalize).flatMap Bundle.entries).Perm
      (s.liveRanges.flatMap LiveRange.entries) := by
    simpa only [List.flatMap_map, PackingBundle.finalize_entries, List.flatMap_assoc] using
      (h.conserved.flatMap_right LiveRange.entries)
  constructor
  · intro b hb
    obtain ⟨p, hp, rfl⟩ := List.mem_map.mp (by simpa using hb : b ∈ bs.map PackingBundle.finalize)
    exact ⟨p, h.valid p hp, p.finalize_entries, rfl⟩
  · intro r hr
    obtain ⟨p, hp, hm⟩ := List.mem_flatMap.mp (h.conserved.mem_iff.mpr hr)
    exact ⟨p.finalize, by simp; exact ⟨p, hp, rfl⟩, (h.valid p hp).containsGroup hm⟩
  · simpa using perm
  · rw [List.toList_toArray]
    apply (perm.symm.map _).nodup
    simpa [LiveRangeScan.anchors, LiveRange.entries, List.map_flatMap, Function.comp_def] using wf.2.1

theorem pack_correct (a : AllocationTarget T) (s : LiveRangeScan T)
    (h : WellFormed a s) (requests : List MergeRequest) :
    PackingCorrect a s (pack s requests) :=
  ((initial_packing h).run requests).finalize h

end CloverJIT.Allocation
