import CloverJIT.Allocation.Progress
import CloverJIT.Allocation.FeasibilityProofs

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {scratch : Scratch T}
  {scan : LiveRangeScan T} {bs : Array (Bundle T)} {s : Assignment bs}
  {sl : SliceId bs.size} {t u : T.AllocationType}

/-- A half-phase only needs overlap. A full-phase demand outranks both
    halves, so another flexible demand blocking it must also be full. -/
theorem Occurrence.blocker_covers {o : Occurrence T t} {v : Occurrence T u}
    (req : o.requirement = .anyRegister) (flex : v.requirement = .anyRegister)
    (overlap : o.minimumCoverage.overlaps v.minimumCoverage) (high : o.rank ≤ v.rank) :
    v.minimumCoverage.covers o.minimumCoverage := by
  have same := o.overlap_same_instruction v overlap
  have ho := o.minimumCoverage_inside
  have hv := v.minimumCoverage_inside
  simp only [rank, req, flex] at high
  split at high <;> split at high <;>
    simp only [Interval.covers, Interval.overlaps, Interval.length, next, Position] at * <;>
    constructor <;> omega

private theorem scanned_register {o : Occurrence T t}
    (mem : (⟨t, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries)
    (req : o.requirement = .anyRegister) :
    RegisterDemand.mk o.minimumCoverage t o.anchor ∈ scan.registerDemands := by
  obtain ⟨r, hr, h⟩ := List.mem_flatMap.mp mem
  obtain ⟨v, hv, eq⟩ := List.mem_map.mp h
  cases eq
  exact List.mem_flatMap.mpr ⟨r, hr, List.mem_filterMap.mpr ⟨v, hv, by simp [req]⟩⟩

private theorem scanned_fixed {o : Occurrence T t} {l : ProgramLocation T t}
    (mem : (⟨t, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries)
    (req : o.requirement = .fixedLocation l) :
    FixedDemand.mk o.minimumCoverage l.storage ∈ scan.fixedDemands := by
  obtain ⟨r, hr, h⟩ := List.mem_flatMap.mp mem
  obtain ⟨v, hv, eq⟩ := List.mem_map.mp h
  cases eq
  exact List.mem_flatMap.mpr ⟨r, hr, List.mem_filterMap.mpr ⟨v, hv, by simp [req]⟩⟩

namespace Assignment

private def assignedRegister (x : Slice T t) : Option T.ProgramStorage :=
  match x.location with
  | some (.physical (.reg r)) => some (T.registerStorage r)
  | _ => none

private def annotated (s : Assignment bs) : List (Entry T × Option T.ProgramStorage) :=
  (List.finRange bs.size).flatMap fun i =>
    (s.slices i).flatMap fun x =>
      (x.selected bs[i].occurrences).map fun o => (⟨_, o⟩, assignedRegister x)

private theorem annotated_entries (s : Assignment bs) :
    s.annotated.map Prod.fst = s.ownedEntries := by
  simp only [annotated, ownedEntries, List.map_flatMap, List.map_map, Function.comp_def]

private def charge (a : AllocationTarget T) (t : T.AllocationType) (m : Interval)
    (e : Entry T × Option T.ProgramStorage) : Option (T.ProgramStorage × OccurrenceAnchor) :=
  match e.2, e.1.2.requirement with
  | some r, .anyRegister =>
    if a.registerClass e.1.1 = a.registerClass t ∧ e.1.2.minimumCoverage.covers m
    then some (r, e.1.2.anchor) else none
  | _, _ => none

/-- A conservative list for counting only. Even an evictable slice can
    contribute. No candidate probes, overlap queries or priorities are needed. -/
def blockers (s : Assignment bs) (a : AllocationTarget T) (t : T.AllocationType) (m : Interval) :=
  s.annotated.filterMap (charge a t m)

theorem Partitioned.blockers_distinct (h : s.Partitioned) (packed : PackingCorrect a scan bs)
    (t : T.AllocationType) (m : Interval) :
    ((s.blockers a t m).map Prod.snd).Nodup := by
  have unique := packed.unique
  rw [← h.entries_eq, ← annotated_entries, List.map_map] at unique
  apply List.pairwise_map.mpr
  apply List.Pairwise.filterMap _ _ (List.pairwise_map.mp unique)
  intro x y ne b hb c hc
  unfold charge at hb hc
  split at hb <;> try contradiction
  split at hb <;> try contradiction
  split at hc <;> try contradiction
  split at hc <;> try contradiction
  cases hb
  cases hc
  exact ne

private theorem charged {m : Interval} {b : T.ProgramStorage × OccurrenceAnchor}
    (mem : b ∈ s.blockers a t m) :
    ∃ i : Fin bs.size, ∃ x ∈ s.slices i, ∃ o ∈ x.selected bs[i].occurrences,
      x.location.isSome ∧ o.requirement = .anyRegister ∧
      a.registerClass bs[i].allocationType = a.registerClass t ∧
      o.minimumCoverage.covers m ∧ b.2 = o.anchor := by
  obtain ⟨e, he, eq⟩ := List.mem_filterMap.mp mem
  obtain ⟨i, _, hi⟩ := List.mem_flatMap.mp he
  obtain ⟨x, hx, mapped⟩ := List.mem_flatMap.mp hi
  obtain ⟨o, ho, rfl⟩ := List.mem_map.mp mapped
  refine ⟨i, x, hx, o, ho, ?_⟩
  simp only [charge] at eq
  split at eq <;> try contradiction
  rename_i r reg req
  split at eq <;> try contradiction
  rename_i both
  cases eq
  refine ⟨?_, req, both.1, both.2, rfl⟩
  unfold assignedRegister at reg
  split at reg <;> simp_all only [Option.isSome_some, reduceCtorEq]

theorem exists_unblocked_candidate (laws : TargetLaws a scratch) (packed : PackingCorrect a scan bs)
    (feasible : Feasible a scan) (h : s.Partitioned) (pending : s.Unassigned sl)
    {o : Occurrence T bs[sl.bundle].allocationType}
    (owns : s.Owns sl o.anchor)
    (scanned : (⟨_, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries)
    (req : o.requirement = .anyRegister) :
    ∃ r ∈ available a scan.fixedDemands bs[sl.bundle].allocationType o.minimumCoverage,
      r ∉ (s.blockers a bs[sl.bundle].allocationType o.minimumCoverage).map Prod.fst := by
  apply feasible.exists_unblocked laws (scanned_register scanned req) _ (h.blockers_distinct packed _ _)
  · intro b hb
    obtain ⟨i, x, hx, v, hv, _, flex, cls, covers, eq⟩ := charged hb
    rw [eq]
    exact mem_demand (scanned_register (h.mem_scan packed hx hv) flex) cls covers
  · intro b hb
    obtain ⟨i, x, hx, v, hv, placed, _, _, _, eq⟩ := charged hb
    rw [eq]
    exact Ne.symm (h.pending_ne_assigned packed pending owns hx placed (List.mem_map_of_mem hv))

private theorem mem_blockers {m : Interval} {i : Fin bs.size}
    {x : Slice T bs[i].allocationType} {o : Occurrence T bs[i].allocationType}
    {r : T.ProgramRegisterAccess bs[i].allocationType}
    (hx : x ∈ s.slices i) (ho : o ∈ x.selected bs[i].occurrences)
    (loc : x.location = some (.physical (.reg r))) (flex : o.requirement = .anyRegister)
    (cls : a.registerClass bs[i].allocationType = a.registerClass t)
    (covers : o.minimumCoverage.covers m) :
    T.registerStorage r ∈ (s.blockers a t m).map Prod.fst := by
  apply List.mem_map.mpr
  refine ⟨(T.registerStorage r, o.anchor), List.mem_filterMap.mpr
    ⟨(⟨_, o⟩, assignedRegister x), ?_, ?_⟩, rfl⟩
  · exact List.mem_flatMap.mpr ⟨i, List.mem_finRange i,
      List.mem_flatMap.mpr ⟨x, hx, List.mem_map.mpr ⟨o, ho, rfl⟩⟩⟩
  · simp only [assignedRegister, loc, charge, flex]
    split
    · rfl
    · rename_i no; exact False.elim (no ⟨cls, covers⟩)

/-- A register outside the conservative list need not be free. Every
    actual conflict must, however, have strictly lower rank. -/
private theorem lower_rank (laws : TargetLaws a scratch) (packed : PackingCorrect a scan bs)
    (valid : s.Valid a) {o : Occurrence T t} (req : o.requirement = .anyRegister)
    {r : T.ProgramRegisterAccess t} (ok : a.validFixed (.reg r))
    (avail : T.registerStorage r ∈ available a scan.fixedDemands t o.minimumCoverage)
    (absent : T.registerStorage r ∉ (s.blockers a t o.minimumCoverage).map Prod.fst)
    {i : Fin bs.size} {e : SliceEntry T bs[i].allocationType} (mem : e ∈ s.entries i)
    (hit : e.victim a ⟨t, .physical (.reg r), [o.minimumCoverage]⟩ bs[i].occurrences) :
    e.1.rank bs[i].occurrences e.2 < o.rank := by
  apply Nat.lt_of_not_ge
  intro high
  have pos : 0 < o.rank := by
    simp only [Occurrence.rank, req]
    split <;> decide
  obtain ⟨v, xs, cov, rank⟩ := valid.positive_rank mem (Nat.lt_of_lt_of_le pos high)
  rw [rank] at high
  have hx : e.1 ∈ s.slices i := by
    rw [← SliceEntry.fst_entries (s.slices i)]
    exact List.mem_map_of_mem mem
  have hv : v ∈ e.1.selected bs[i].occurrences := by rw [xs]; exact List.mem_cons_self
  unfold SliceEntry.victim SliceEntry.occupant at hit
  cases loc : e.1.location with
  | none => simp [loc] at hit
  | some dst =>
    have legal := valid.2.1 i e.1 hx dst (by simp [loc])
    obtain ⟨suitable, accepts⟩ := (Bool.and_eq_true _ _).mp legal
    cases dst with
    | spill => simp [loc, SliceEntry.atLocation, Occupant.conflicts, Location.interferes] at hit
    | physical l =>
      simp only [loc, Option.map_some, Option.any_some, SliceEntry.atLocation,
        Occupant.conflicts, Location.interferes, cov] at hit
      simp at hit
      obtain ⟨alias, overlap⟩ := hit
      cases kind : v.requirement with
      | anyLocation =>
        simp only [Occurrence.rank, kind] at high
        exact Nat.not_le_of_lt pos high
      | fixedLocation fixed =>
        rw [xs] at accepts
        simp [kind, LocationRequirement.accepts] at accepts
        have reserved := scanned_fixed (valid.1.mem_scan packed hx hv) kind
        have free := List.all_eq_true.mp (List.mem_filter.mp avail).2 _ reserved
        rw [← accepts] at alias
        exact (of_decide_eq_true free) overlap alias
      | anyRegister =>
        cases l with
        | stack slot => exact laws.registerStack r slot alias
        | reg reg =>
          have dstOk := (Bool.and_eq_true _ _).mp suitable |>.1
          obtain ⟨cls, same⟩ := laws.registerAlias r reg ok dstOk alias
          rw [same] at absent
          exact absent (mem_blockers hx hv loc kind cls.symm
            (Occurrence.blocker_covers req kind overlap high))

/-- An unsplittable flexible slice can take an ABI register, possibly
    displacing several occupants. This is independent of the strategy. -/
theorem exists_register_placement (laws : TargetLaws a scratch)
    (packed : PackingCorrect a scan bs) (feasible : Feasible a scan)
    (valid : s.Valid a) (pending : s.Unassigned sl) (w : Weight T)
    {x : Slice T bs[sl.bundle].allocationType} {rest}
    {o : Occurrence T bs[sl.bundle].allocationType}
    (row : (s.slices sl.bundle).drop sl.index = x :: rest)
    (req : o.requirement = .anyRegister)
    (xs : x.selected bs[sl.bundle].occurrences = [o])
    (cov : x.coverage bs[sl.bundle].occurrences (x.outgoing (rest.head?.bind Slice.incoming)) =
      [o.minimumCoverage])
    (rank : x.rank bs[sl.bundle].occurrences (x.outgoing (rest.head?.bind Slice.incoming)) =
      o.rank) :
    ∃ r, s.tryStep a w sl (.place (.physical (.reg r))) ≠ none := by
  have get : (s.slices sl.bundle)[sl.index]? = some x := by rw [← List.head?_drop, row]; rfl
  have free : x.location = none := by simpa [Unassigned, get] using pending
  have has : o ∈ x.selected bs[sl.bundle].occurrences := by rw [xs]; exact List.mem_cons_self
  have owns : s.Owns sl o.anchor := ⟨x, get, List.mem_map_of_mem has⟩
  have scanned := valid.1.mem_scan packed (List.mem_of_getElem? get) has
  obtain ⟨key, avail, absent⟩ :=
    exists_unblocked_candidate laws packed feasible valid.1 pending owns scanned req
  obtain ⟨l, pool, rfl⟩ := List.mem_map.mp (List.mem_filter.mp avail).1
  have ok := laws.candidateValid _ _ pool
  obtain ⟨reg, _, rfl⟩ := List.mem_map.mp pool
  let r := a.access bs[sl.bundle].allocationType reg
  refine ⟨r, fun failed => (ReferenceStrategy.place_failed row free _).mp failed ?_⟩
  constructor
  · unfold Slice.accepts
    rw [xs]
    have member := (List.mem_filter.mp avail).1
    simp only [ProgramLocation.storage] at member
    simp only [r, ok, member, req, LocationRequirement.accepts, List.all_cons, List.all_nil,
      decide_true, Bool.true_or, Bool.and_true]
  · rw [cov]
    apply List.all_eq_true.mpr
    intro i _
    apply List.all_eq_true.mpr
    intro e mem
    rw [Bool.or_eq_true]
    let inc : Occupant T := ⟨bs[sl.bundle].allocationType, .physical (.reg r), [o.minimumCoverage]⟩
    by_cases hit : e.victim a inc bs[i].occurrences
    · have low := lower_rank laws packed valid req ok avail absent mem hit
      rw [← rank] at low
      exact .inr (decide_eq_true (Or.inl low))
    · left
      exact congrArg Bool.not (Bool.eq_false_iff.mpr hit)

end Assignment
end CloverJIT.Allocation
