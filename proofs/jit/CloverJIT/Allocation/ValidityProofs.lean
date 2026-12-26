import CloverJIT.Allocation.Validity
import CloverJIT.Allocation.AssignmentProofs

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {b : Bundle T} {ty : T.AllocationType}

-- The library proof of List.take_add uses Classical.choice.
theorem take_sum {α : Type} (xs : List α) (i j : Nat) :
    xs.take (i + j) = xs.take i ++ (xs.drop i).take j := by
  induction i generalizing xs with
  | zero => simp
  | succ i ih => cases xs <;> simp [Nat.succ_add, ih]

theorem Assignment.initial_valid {bs : Array (Bundle T)}
    (wf : ∀ b ∈ bs, WellFormedBundle a b) : (initial bs).Valid a := by
  refine ⟨initial_partitioned wf, ?_, ?_⟩
  · intro i sl h loc mem
    rw [initial_unassigned bs i sl h] at mem
    contradiction
  · simp [ConflictFree, occupants, initial, Slice.withOutgoing, Slice.whole]
    rw [List.flatMap_eq_nil_iff.mpr (by simp)]
    exact .nil

/-- Counting owners by list position also distinguishes duplicate slices. -/
private theorem count_owners {ss : List (Slice T ty)} {lo hi k : Nat}
    (bounds : lo :: ss.map Slice.endIdx = ss.map Slice.beginIdx ++ [hi])
    (ordered : ∀ s ∈ ss, s.beginIdx ≤ s.endIdx) :
    lo ≤ hi ∧ (ss.filter fun s => decide (s.beginIdx ≤ k ∧ k < s.endIdx)).length =
      if lo ≤ k ∧ k < hi then 1 else 0 := by
  induction ss generalizing lo with
  | nil => simp at bounds; simp [bounds]
  | cons s ss ih =>
    simp only [List.map_cons, List.cons_append, List.cons.injEq] at bounds
    obtain ⟨rfl, bounds⟩ := bounds
    obtain ⟨le, count⟩ := ih bounds (fun t ht => ordered t (by simp [ht]))
    have h := ordered s (by simp)
    refine ⟨Nat.le_trans h le, ?_⟩
    simp only [List.filter_cons, decide_eq_true_eq]
    rcases Nat.lt_or_ge k s.beginIdx with h₁ | h₁
    · simp only [count, false_and, ite_false,
        Nat.not_le.mpr h₁, Nat.not_le.mpr (Nat.lt_of_lt_of_le h₁ h)]
    rcases Nat.lt_or_ge k s.endIdx with h₂ | h₂
    · simp only [List.length_cons, count, and_self, false_and, ite_true, ite_false,
        h₁, h₂, Nat.not_le.mpr h₂, Nat.lt_of_lt_of_le h₂ le]
    · simp only [count, true_and, ite_false, h₁, h₂, Nat.not_lt.mpr h₂]

theorem ValidPartition.uniqueOwner {ss : List (Slice T b.allocationType)}
    (h : ValidPartition b ss) (k : Fin b.occurrences.length) :
    (ss.filter fun s => decide (s.beginIdx ≤ k.val ∧ k.val < s.endIdx)).length = 1 := by
  have eq := (count_owners (k := k.val) h.2.1 (fun s hs => (h.2.2.2.1 s hs).1)).2
  exact eq.trans (ite_eq_left ⟨Nat.zero_le _, k.isLt⟩)

private theorem member_info {s : Slice T ty} {out : Option Position}
    {ss : List (Slice T ty)} (mem : (s, out) ∈ Slice.withOutgoing ss) :
    s ∈ ss ∧ ∃ pre post, ss = pre ++ s :: post ∧
      s.outgoing (post.head?.bind Slice.incoming) = out := by
  induction ss with
  | nil => contradiction
  | cons x xs ih =>
    rcases List.mem_cons.mp mem with h | h
    · obtain ⟨rfl, rfl⟩ := Prod.mk.inj h
      exact ⟨by simp, [], xs, rfl, rfl⟩
    · obtain ⟨hs, pre, post, eq, ho⟩ := ih h
      exact ⟨List.mem_cons_of_mem _ hs, x :: pre, post, by rw [eq]; rfl, ho⟩

/-- Recover the strict endpoint bound directly from a slice entry. -/
theorem ValidPartition.member_endpoints {ss : List (Slice T b.allocationType)}
    {s : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) :
    s ∈ ss ∧ ∀ p q, s.incoming = some p → out = some q → p < q := by
  obtain ⟨hs, pre, post, eq, ho⟩ := member_info mem
  refine ⟨hs, ?_⟩
  intro p q inc hq
  rw [eq] at h
  cases post with
  | nil => simp [Slice.outgoing, inc, hq] at ho
  | cons y ys => exact h.strictEndpoints inc (ho.trans hq)

theorem ValidPartition.member_bounds {ss : List (Slice T b.allocationType)}
    {s : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) :
    s.beginIdx ≤ s.endIdx ∧ (s.positions b.occurrences).Pairwise (· ≤ ·) := by
  have hs := (member_info mem).1
  exact ⟨(h.2.2.2.1 s hs).1, (List.pairwise_flatMap.mp h.2.2.2.2.2).1 s hs⟩

/-- The endpoint checks determine the initial group. Thereafter every
    definition begins a new group and all other occurrences are uses. -/
theorem ValidPartition.firstGroup {ss : List (Slice T b.allocationType)}
    {s : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) :
    match s.selected b.occurrences with
    | [] => s.incoming.isSome ∧ out.isSome
    | o :: _ => (s.incoming = none ∧ o.kind = .defn) ∨
        (∃ p, s.incoming = some p ∧ o.kind = .use ∧ p ≤ o.orderPosition) := by
  obtain ⟨le, sorted⟩ := h.member_bounds mem
  have ends := h.2.2.2.2.1 _ mem
  simp only [Slice.endpoints] at ends
  split at ends
  · rename_i eq
    simpa [Slice.selected, eq] using ends
  · rename_i ne
    have head : (s.selected b.occurrences).head? = b.occurrences[s.beginIdx]? := by
      simp [Slice.selected, List.head?_take, List.head?_drop, show s.endIdx - s.beginIdx ≠ 0 by omega]
    rw [← head] at ends
    unfold Slice.positions at sorted
    cases xs : s.selected b.occurrences with
    | nil => simp [xs] at ends
    | cons o os =>
      cases hp : s.incoming with
      | none =>
        cases hk : o.kind <;> simp [xs, hp, hk] at ends ⊢
      | some p =>
        have bound : p ≤ o.orderPosition := by
          simp only [hp, xs, Option.toList_some, List.singleton_append, List.map_cons] at sorted
          exact (List.pairwise_cons.mp sorted).1 _ (by simp)
        cases hk : o.kind <;> simp [xs, hp, hk, bound] at ends ⊢

/-- Extending a run preserves its first occupied position. A definition
    starts a new run which covers at least the definition itself. -/
private theorem scan_nonempty (out : Option Position) (r : Run)
    (xs : List (Occurrence T ty)) (pos : r.origin.start < r.stop) :
    ∀ run ∈ Run.scan out r xs, run.origin.start < run.stop := by
  induction xs generalizing r with
  | nil =>
    rw [Run.scan, List.forall_mem_singleton]
    exact Nat.lt_of_lt_of_le pos (Nat.le_max_left _ _)
  | cons o os ih =>
    cases hk : o.kind with
    | use =>
      simp only [Run.scan, hk]
      exact ih (r.extend o.minimumCoverage.stop) (Nat.lt_of_lt_of_le pos (Nat.le_max_left _ _))
    | defn =>
      simp only [Run.scan, hk, List.forall_mem_cons]
      exact ⟨pos, ih (Run.defined o) o.minimumCoverage_contains.2⟩

/-- Every physical run covers its origin, even for an empty bridge.
    Occupancy alone does not assert that the value can already be read. -/
theorem ValidPartition.run_nonempty {ss : List (Slice T b.allocationType)}
    {s : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) :
    ∀ run ∈ s.runs b.occurrences out, run.origin.start < run.stop := by
  have first := h.firstGroup mem
  unfold Slice.runs
  cases xs : s.selected b.occurrences with
  | nil =>
    simp only [xs] at first
    obtain ⟨p, hp⟩ := Option.isSome_iff_exists.mp first.1
    obtain ⟨q, hq⟩ := Option.isSome_iff_exists.mp first.2
    have lt := (h.member_endpoints mem).2 p q hp hq
    simp only [hp, hq, Run.scan, List.forall_mem_singleton, Option.getD_some]
    exact Nat.lt_of_lt_of_le lt (Nat.le_max_right _ _)
  | cons o os =>
    simp only [xs] at first
    rcases first with ⟨hp, _⟩ | ⟨p, hp, hk, le⟩
    · rw [hp]
      exact scan_nonempty out (Run.defined o) os o.minimumCoverage_contains.2
    · simp only [hp, Run.scan, hk]
      simp only [Occurrence.orderPosition, hk] at le
      have lt := Nat.lt_of_le_of_lt (Nat.le_trans le (early_le _)) o.minimumCoverage_contains.2
      exact scan_nonempty out _ os (Nat.lt_of_lt_of_le lt (Nat.le_max_right _ _))

def Occurrence.definitionOrigin (o : Occurrence T ty) : Option Origin :=
  match o.kind with
  | .defn => some (.definition o.anchor o.position)
  | .use => none

private theorem scan_origins (out : Option Position) (r : Run) (xs : List (Occurrence T ty)) :
    (Run.scan out r xs).map Run.origin = r.origin :: xs.filterMap Occurrence.definitionOrigin := by
  induction xs generalizing r with
  | nil => rfl
  | cons o os ih =>
    cases hk : o.kind <;>
      simp [Run.scan, hk, ih, Occurrence.definitionOrigin, Run.defined, Run.extend]

/-- The list of origins is exact, including the incoming-only bridge case. -/
theorem ValidPartition.origins {ss : List (Slice T b.allocationType)}
    {s : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) :
    (s.runs b.occurrences out).map Run.origin =
      s.incoming.toList.map Origin.incoming ++
        (s.selected b.occurrences).filterMap Occurrence.definitionOrigin := by
  have first := h.firstGroup mem
  unfold Slice.runs
  cases hp : s.incoming with
  | some p => simp [scan_origins]
  | none =>
    cases xs : s.selected b.occurrences with
    | nil => rfl
    | cons o os =>
      simp [xs, hp] at first
      simp [scan_origins, Run.defined, Occurrence.definitionOrigin, first]

/-- A split receipt or an owned definition witnesses coverage at its
    position, without needing to identify its run by index. -/
theorem ValidPartition.origin_covered {ss : List (Slice T b.allocationType)}
    {s : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) {origin : Origin}
    (present : origin ∈ s.incoming.toList.map Origin.incoming ++
      (s.selected b.occurrences).filterMap Occurrence.definitionOrigin) :
    ∃ i ∈ s.coverage b.occurrences out, i.contains origin.start := by
  rw [← h.origins mem] at present
  obtain ⟨r, hr, rfl⟩ := List.mem_map.mp present
  exact ⟨r.interval, List.mem_map_of_mem hr, Nat.le_refl _, h.run_nonempty mem r hr⟩

/-- Every preceding occurrence finishes by the next definition. This
    statement survives taking an arbitrary contiguous slice. -/
def separated (x y : Occurrence T ty) : Prop :=
  y.kind = .defn → x.minimumCoverage.stop ≤ y.position

theorem WellFormedBundle.separated (wf : WellFormedBundle a b) :
    b.occurrences.Pairwise separated := by
  obtain ⟨p, valid, entries, _⟩ := wf
  let rel := fun x y : Entry T => y.snd.kind = .defn → x.snd.minimumCoverage.stop ≤ y.snd.position
  suffices b.entries.Pairwise rel by
    simp only [Bundle.entries, List.pairwise_map] at this
    exact this
  rw [entries, List.pairwise_flatMap]
  constructor
  · intro r hr
    obtain ⟨d, uses, eq, _, _, _, hs, sorted⟩ := (valid.ranges r hr).decompose
    simp only [LiveRange.entries, List.pairwise_map, eq, List.pairwise_cons, rel]
    constructor
    · intro u hu hd
      simp [(hs u hu).1] at hd
    · apply sorted.imp_of_mem
      intro x y _ hy _ hd
      simp [(hs y hy).1] at hd
  · apply valid.sorted.imp_of_mem
    intro r t hr ht before x hx y hy
    obtain ⟨u, hu, rfl⟩ := List.mem_map.mp hx
    obtain ⟨v, hv, rfl⟩ := List.mem_map.mp hy
    obtain ⟨i, hi, _, c⟩ := (valid.ranges r hr).coverage
    obtain ⟨j, hj, _, d⟩ := (valid.ranges t ht).coverage
    simp only [PackingBundle.before, PackingBundle.interval, hi, hj, Option.getD_some] at before
    change v.kind = .defn → u.minimumCoverage.stop ≤ v.position
    intro hd
    have le := (d v hv).1
    simp only [Occurrence.minimumCoverage, hd] at le
    exact Nat.le_trans (c u hu).2 (Nat.le_trans before le)

private abbrev Ordered (rs : List Run) :=
  rs.Pairwise fun x y => x.stop ≤ y.origin.start

private theorem scan_order (out : Option Position) (r : Run) (xs : List (Occurrence T ty))
    (sep : xs.Pairwise separated) (hle : r.origin.start ≤ r.stop)
    (bound : ∀ d ∈ xs, d.kind = .defn → r.stop ≤ d.position) :
    Ordered (Run.scan out r xs) ∧
      ∀ t ∈ Run.scan out r xs, r.origin.start ≤ t.origin.start := by
  induction xs generalizing r with
  | nil => simp [Run.scan, Ordered, Run.extend]
  | cons o os ih =>
    obtain ⟨ho, tail⟩ := List.pairwise_cons.mp sep
    have rest : ∀ d ∈ os, d.kind = .defn → r.stop ≤ d.position :=
      fun d hd => bound d (List.mem_cons_of_mem _ hd)
    cases hk : o.kind with
    | use =>
      simp only [Run.scan, hk]
      apply ih (r.extend o.minimumCoverage.stop) tail (Nat.le_trans hle (Nat.le_max_left _ _))
      exact fun d hd h => Nat.max_le.mpr ⟨(rest d hd h), (ho d hd h)⟩
    | defn =>
      have pos := Nat.lt_of_sub_pos o.minimumCoverage_nonempty
      have le : o.position ≤ o.minimumCoverage.stop := by
        simpa [Occurrence.minimumCoverage, hk] using Nat.le_of_lt pos
      obtain ⟨ordered, lower⟩ := ih (Run.defined o) tail le ho
      have before := bound o (by simp) hk
      simp only [Run.scan, hk, Ordered, List.pairwise_cons, List.forall_mem_cons]
      exact ⟨⟨fun t ht => Nat.le_trans before (lower t ht), ordered⟩,
        Nat.le_refl _, fun t ht => Nat.le_trans hle (Nat.le_trans before (lower t ht))⟩

theorem ValidPartition.internalNonOverlap {ss : List (Slice T b.allocationType)}
    {s : Slice T b.allocationType} {out : Option Position} (h : ValidPartition b ss)
    (wf : WellFormedBundle a b) (mem : (s, out) ∈ Slice.withOutgoing ss) :
    (s.coverage b.occurrences out).Pairwise fun i j => i.stop ≤ j.start := by
  have sep : (s.selected b.occurrences).Pairwise separated := (WellFormedBundle.separated wf).drop.take
  have first := h.firstGroup mem
  unfold Slice.coverage
  rw [List.pairwise_map]
  change Ordered (s.runs b.occurrences out)
  unfold Slice.runs
  cases xs : s.selected b.occurrences with
  | nil =>
    cases s.incoming <;> simp [Run.scan, Ordered]
  | cons o os =>
    rw [xs] at sep
    simp only [xs] at first
    rcases first with ⟨hp, hk⟩ | ⟨p, hp, hk, le⟩
    · rw [hp]
      have pos := Nat.lt_of_sub_pos o.minimumCoverage_nonempty
      have le : o.position ≤ o.minimumCoverage.stop := by
        simpa [Occurrence.minimumCoverage, hk] using Nat.le_of_lt pos
      obtain ⟨ho, tail⟩ := List.pairwise_cons.mp sep
      exact (scan_order out (Run.defined o) os tail le ho).1
    · rw [hp]
      have before : p ≤ o.minimumCoverage.stop := by
        simp only [Occurrence.orderPosition, Occurrence.minimumCoverage, hk, early, Position] at le ⊢
        omega
      refine (scan_order out ⟨.incoming p, p⟩ _ sep (Nat.le_refl _) ?_).1
      intro d hd defn
      rcases List.mem_cons.mp hd with rfl | hd
      · simp [hk] at defn
      · exact Nat.le_trans before ((List.pairwise_cons.mp sep).1 d hd defn)

end CloverJIT.Allocation
