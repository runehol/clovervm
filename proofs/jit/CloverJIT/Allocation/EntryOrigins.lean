import CloverJIT.Allocation.UseAgreement

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {bs : Array (Bundle T)}
  {scan : LiveRangeScan T} {b : Bundle T} {e : BlockEdgeId} {exit entry : Position}

/-- The scanner exposes every range live at entry as a parameter supplied
    by this arm. The positions are explicit even on a parameterless edge. -/
def LiveRangeScan.EntryComplete (scan : LiveRangeScan T) (e : BlockEdgeId)
    (exit entry : Position) : Prop :=
  ∀ r ∈ scan.liveRanges, ∀ i, r.coverage = some i → i.contains entry →
    ∃ d, r.occurrences.head? = some d ∧ d.position = entry ∧
      ∃ arg, (⟨e, arg, d.anchor, exit, entry⟩ : EdgeBinding) ∈ scan.edgeBindings

-- Recover the scanned range of any packed occurrence.
private theorem scanned (packed : PackingCorrect a scan bs) (hb : b ∈ bs)
    {o : Occurrence T b.allocationType} (ho : o ∈ b.occurrences) :
    ∃ r ∈ scan.liveRanges, ∃ u ∈ r.occurrences, (⟨_, u⟩ : Entry T) = ⟨_, o⟩ := by
  have mem : (⟨_, o⟩ : Entry T) ∈ bs.toList.flatMap Bundle.entries :=
    List.mem_flatMap.mpr ⟨b, by simpa using hb, List.mem_map_of_mem ho⟩
  obtain ⟨r, hr, row⟩ := List.mem_flatMap.mp (packed.conserved.mem_iff.mp mem)
  exact ⟨r, hr, List.mem_map.mp row⟩

-- A packed use has exactly one bundle and one index in it. This lets us
-- apply the forward packing theorem at an arbitrary index of a final slice.
theorem PackingCorrect.packed_use (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (hb : b ∈ bs) {k : Nat} {u : Occurrence T b.allocationType}
    (atK : b.occurrences[k]? = some u) (use : u.kind = .use) :
    ∃ r ∈ scan.liveRanges, ∃ o ∈ r.occurrences, o.minimumCoverage = u.minimumCoverage ∧
      ∃ d, r.occurrences.head? = some d ∧
        supplyingDefinition b.occurrences k = some (d.anchor, d.position) := by
  obtain ⟨r, hr, o, ho, eq⟩ := scanned packed hb (List.mem_of_getElem? atK)
  have kind := congrArg (fun a : Entry T => a.snd.kind) eq
  have anchorEq := congrArg (fun a : Entry T => a.snd.anchor) eq
  have cov := congrArg (fun a : Entry T => a.snd.minimumCoverage) eq
  obtain ⟨other, hm, group⟩ := packed.groups r hr
  obtain ⟨d, head, _, j, v, atJ, anchor, _, _, sup⟩ :=
    Bundle.containsGroup.use_supplier group (wf.1 _ hr) ho (kind.trans use)
  have unique := packed.unique
  simp only [Bundle.entries, List.map_flatMap, List.map_map, Function.comp_def] at unique
  have here : b ∈ bs.toList := by simpa using hb
  obtain ⟨i, hi⟩ := List.getElem?_of_mem here
  obtain ⟨l, hl⟩ := List.getElem?_of_mem (show other ∈ bs.toList by simpa using hm)
  have same := Assignment.same_index unique hi hl
    (List.mem_map_of_mem (f := Occurrence.anchor) (List.mem_of_getElem? atK))
    (List.mem_map.mpr ⟨v, List.mem_of_getElem? atJ, anchor.trans anchorEq⟩)
  subst l
  cases Option.some.inj (hi.symm.trans hl)
  have inner : (b.occurrences.flatMap fun x => [x.anchor]).Nodup := by
    rw [← List.map_eq_flatMap]
    exact (List.pairwise_flatMap.mp unique).1 _ here
  have index := Assignment.same_index inner atK atJ List.mem_cons_self
    (List.mem_singleton.mpr (anchor.trans anchorEq).symm)
  subst j
  exact ⟨r, hr, o, ho, cov, d, head, sup⟩

private def EarlierSupplier (b : Bundle T) (entry : Position) (k : Nat) : Prop :=
  ∃ key q, supplyingDefinition b.occurrences k = some (key, q) ∧ q < entry

variable (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (complete : scan.EntryComplete e exit entry) (hb : b ∈ bs)

include wf packed complete hb in
private theorem old_use {k : Nat} {u : Occurrence T b.allocationType}
    (atK : b.occurrences[k]? = some u) (use : u.kind = .use) (old : EarlierSupplier b entry k) :
    u.minimumCoverage.stop ≤ entry := by
  obtain ⟨r, hr, o, ho, cov, d, head, sup⟩ := PackingCorrect.packed_use wf packed hb atK use
  obtain ⟨key, q, supply, lt⟩ := old
  cases Option.some.inj (sup.symm.trans supply)
  obtain ⟨i, hi, _, covers⟩ := (wf.1 r hr).coverage
  have left := (covers d (List.mem_of_mem_head? head)).1
  have start := Nat.le_trans left d.minimumCoverage_contains.1
  rw [← cov]
  apply Nat.le_trans (covers o ho).2
  apply Nat.le_of_not_lt
  intro extended
  obtain ⟨d', hd, eq, _⟩ := complete r hr i hi ⟨Nat.le_of_lt (Nat.lt_of_le_of_lt start lt), extended⟩
  cases Option.some.inj (head.symm.trans hd)
  exact Nat.ne_of_lt lt eq

private def ParameterOrigin (scan : LiveRangeScan T) (e : BlockEdgeId) (exit entry : Position)
    (org : Origin) : Prop :=
  ∃ arg param, (⟨e, arg, param, exit, entry⟩ : EdgeBinding) ∈ scan.edgeBindings ∧
    org = .definition param entry

include wf packed complete hb in
private theorem def_entry {o : Occurrence T b.allocationType}
    (ho : o ∈ b.occurrences) (defn : o.kind = .defn)
    (here : o.minimumCoverage.contains entry) :
    ParameterOrigin scan e exit entry (Run.defined o).origin := by
  obtain ⟨r, hr, d, hd, eq⟩ := scanned packed hb ho
  have kind : d.kind = .defn := (congrArg (fun a : Entry T => a.snd.kind) eq).trans defn
  have org : Run.defined d = Run.defined o := congrArg (fun a : Entry T => Run.defined a.snd) eq
  have cov : d.minimumCoverage = o.minimumCoverage :=
    congrArg (fun a : Entry T => a.snd.minimumCoverage) eq
  rw [← org]
  rw [← cov] at here
  obtain ⟨i, hi, _, covers⟩ := (wf.1 r hr).coverage
  obtain ⟨param, head, pos, arg, binding⟩ := complete r hr i hi
    ⟨Nat.le_trans (covers d hd).1 here.1, Nat.lt_of_lt_of_le here.2 (covers d hd).2⟩
  obtain ⟨first, uses, os, _, _, _, valid, _⟩ := (wf.1 r hr).decompose
  rw [os] at hd head
  cases Option.some.inj head
  rcases List.mem_cons.mp hd with rfl | hu
  · exact ⟨arg, _, binding, by simp [Run.defined, pos]⟩
  · exact absurd ((valid _ hu).1.symm.trans kind) (by decide)

-- At index k an unfinished run starting at or before entry either begins
-- with a supplied parameter, or still carries an earlier definition and
-- has so far stopped short of covering entry.
private def EntryInvariant (scan : LiveRangeScan T) (b : Bundle T) (e : BlockEdgeId)
    (exit entry : Position) (k : Nat) (r : Run) : Prop :=
  r.origin.start ≤ entry →
    ParameterOrigin scan e exit entry r.origin ∨ (EarlierSupplier b entry k ∧ r.stop ≤ entry)

include wf packed complete hb in
private theorem def_safe {k : Nat} {d : Occurrence T b.allocationType}
    (atK : b.occurrences[k]? = some d) (defn : d.kind = .defn) :
    EntryInvariant scan b e exit entry (k+1) (Run.defined d) := by
  intro le
  change d.position ≤ entry at le
  rcases Nat.lt_or_ge entry d.minimumCoverage.stop with lt | stop
  · exact .inl (def_entry wf packed complete hb (List.mem_of_getElem? atK) defn
      ⟨by simpa [Occurrence.minimumCoverage, defn] using le, lt⟩)
  · refine .inr ⟨⟨d.anchor, d.position, ?_, ?_⟩, stop⟩
    · simp [supplyingDefinition, List.take_add_one, atK, List.foldl_append, defn]
    · exact Nat.lt_of_lt_of_le d.minimumCoverage_contains.2 stop

include wf packed complete hb in
private theorem scan_entry {k : Nat} {r : Run} {xs : List (Occurrence T b.allocationType)}
    {out : Option Position} (safe : EntryInvariant scan b e exit entry k r)
    (aligned : ∀ j o, xs[j]? = some o → b.occurrences[k+j]? = some o)
    (last : ∀ p, out = some p → EarlierSupplier b entry (k + xs.length) → p ≤ entry) :
    ∀ t ∈ Run.scan out r xs, t.interval.contains entry → ParameterOrigin scan e exit entry t.origin := by
  induction xs generalizing k r with
  | nil =>
    intro t ht here
    cases List.mem_singleton.mp ht
    rcases safe here.1 with bound | ⟨old, stop⟩
    · exact bound
    have le : out.getD r.stop ≤ entry := by
      cases eq : out with
      | none => exact stop
      | some p => exact last p eq old
    exact (Nat.not_lt_of_ge (Nat.max_le.mpr ⟨stop, le⟩) here.2).elim
  | cons o xs ih =>
    have atK : b.occurrences[k]? = some o := aligned 0 o rfl
    have tail : ∀ j u, xs[j]? = some u → b.occurrences[k+1+j]? = some u := by
      intro j u hu
      rw [Nat.add_right_comm]
      exact aligned (j+1) u hu
    have finish : ∀ p, out = some p → EarlierSupplier b entry (k+1 + xs.length) → p ≤ entry := by
      rw [Nat.add_right_comm]
      exact last
    rw [Run.scan]
    cases kind : o.kind with
    | use =>
      apply ih _ tail finish
      intro le
      rcases safe le with bound | ⟨old, stop⟩
      · exact .inl bound
      have same : supplyingDefinition b.occurrences (k+1) =
          supplyingDefinition b.occurrences k := by
        simp [supplyingDefinition, List.take_add_one, atK, List.foldl_append, kind]
      exact .inr ⟨by unfold EarlierSupplier; rw [same]; exact old,
        Nat.max_le.mpr ⟨stop, old_use wf packed complete hb atK kind old⟩⟩
    | defn =>
      intro t ht here
      rcases List.mem_cons.mp ht with rfl | ht
      · exact (safe here.1).resolve_right fun h => Nat.not_lt_of_ge h.2 here.2
      · exact ih (def_safe wf packed complete hb atK kind) tail finish t ht here

private theorem receiver {ty : T.AllocationType} {ss : List (Slice T ty)} {x : Slice T ty}
    {p : Position} (mem : (x, some p) ∈ Slice.withOutgoing ss) :
    ∃ y ∈ ss, y.incoming = some p := by
  induction ss with
  | nil => contradiction
  | cons z zs ih =>
    rcases List.mem_cons.mp mem with eq | mem
    · have out := (Prod.mk.inj eq).2
      unfold Slice.outgoing at out
      split at out
      · contradiction
      cases zs with
      | nil => contradiction
      | cons y ys => exact ⟨y, .tail _ List.mem_cons_self, out.symm⟩
    · obtain ⟨y, hy, inc⟩ := ih mem
      exact ⟨y, .tail _ hy, inc⟩

variable {ss : List (Slice T b.allocationType)} {x : Slice T b.allocationType}
  {out : Option Position}

include wf packed complete hb in
/-- A split can extend the last run only as far as the next use. The
    receiver need not own that use, since it may be an empty bridge. -/
private theorem outgoing_bound (part : ValidPartition b ss)
    (mem : (x, out) ∈ Slice.withOutgoing ss) (p : Position) (hout : out = some p)
    (old : EarlierSupplier b entry (x.beginIdx + (x.selected b.occurrences).length)) :
    p ≤ entry := by
  subst out
  obtain ⟨y, hy, inc⟩ := receiver mem
  obtain ⟨src, _, u, source, _, _, atK, use, _, upper, _⟩ :=
    part.splitSource (packed.valid _ hb) hy inc
  have eq := Slice.mem_sources_iff.mpr mem
  rw [source, List.mem_singleton] at eq
  subst src
  obtain ⟨lt, _⟩ := List.getElem?_eq_some_iff.mp atK
  have le := (part.member_bounds mem).1
  have idx : x.beginIdx + (x.selected b.occurrences).length = x.endIdx := by
    simp only [Slice.selected, List.length_take, List.length_drop]
    omega
  rw [idx] at old
  exact Nat.le_trans (Nat.le_trans upper (early_le _))
    (Nat.le_trans (Nat.le_of_lt u.minimumCoverage_contains.2)
      (old_use wf packed complete hb atK use old))

include wf packed complete hb in
/-- Every run covering the entry position starts with a parameter definition
    supplied on the selected edge. No locations or split history are needed. -/
theorem ValidPartition.entry_origin (part : ValidPartition b ss)
    (mem : (x, out) ∈ Slice.withOutgoing ss) {r : Run}
    (hr : r ∈ x.runs b.occurrences out) (here : r.interval.contains entry) :
    ∃ arg param, (⟨e, arg, param, exit, entry⟩ : EdgeBinding) ∈ scan.edgeBindings ∧
      r.origin = .definition param entry := by
  have align : ∀ j o, (x.selected b.occurrences)[j]? = some o →
      b.occurrences[x.beginIdx+j]? = some o := by
    intro j o hit
    rw [Slice.selected, List.getElem?_take, List.getElem?_drop] at hit
    split at hit
    · exact hit
    · contradiction
  have last := outgoing_bound wf packed complete hb part mem
  unfold Slice.runs at hr
  cases inc : x.incoming with
  | some p =>
    rw [inc] at hr
    have safe : EntryInvariant scan b e exit entry x.beginIdx ⟨.incoming p, p⟩ := by
      intro le
      have hx := (part.member_endpoints mem).1
      obtain ⟨_, d, _, _, _, _, _, _, lower, _, _, recv⟩ :=
        part.splitSource (packed.valid _ hb) hx inc
      exact .inr ⟨⟨_, _, recv x hx inc,
        Nat.lt_of_lt_of_le (lt_next d.position) (Nat.le_trans lower le)⟩, le⟩
    exact scan_entry wf packed complete hb safe align last r hr here
  | none =>
    have first := part.firstGroup mem
    cases xs : x.selected b.occurrences with
    | nil => simp [inc, xs] at hr
    | cons d rest =>
      simp [xs, inc] at first
      rw [inc, xs] at hr
      rw [xs] at align last
      have safe := def_safe wf packed complete hb (align 0 d rfl) first
      refine scan_entry wf packed complete hb (xs := rest) safe ?_ ?_ r hr here
      · intro j u hu
        rw [Nat.add_right_comm]
        exact align (j+1) u hu
      · rw [Nat.add_right_comm]
        exact last

end CloverJIT.Allocation
