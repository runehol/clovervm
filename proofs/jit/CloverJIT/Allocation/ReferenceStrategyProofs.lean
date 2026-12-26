import CloverJIT.Allocation.ReferenceStrategy
import CloverJIT.Allocation.StrategyProofs
import CloverJIT.Allocation.SplittabilityProofs

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {a : AllocationTarget T}
  {bs : Array (Bundle T)} {s : Assignment bs} {sl : SliceId bs.size} {w : Weight T}

namespace Assignment

/-- Different typed accesses to the same storage face exactly the same
    conflicts. Eligibility of the particular access is checked separately. -/
theorem permits_same_storage {l r : ProgramLocation T ty} (eq : l.storage = r.storage)
    (s : Assignment bs) (a : AllocationTarget T) (w : Weight T) (cov : List Interval)
    (p : Priority) :
    s.permits a w ⟨ty, .physical l, cov⟩ p = s.permits a w ⟨ty, .physical r, cov⟩ p := by
  have same : (Occupant.mk ty (.physical l) cov).conflicts a =
      (Occupant.mk ty (.physical r) cov).conflicts a := by
    funext y
    cases y with
    | mk t loc ys =>
      cases loc <;> simp [Occupant.conflicts, Location.interferes, eq]
  simp only [permits, canonicalPlacement, SliceEntry.victim, same]

theorem permits_fresh (s : Assignment bs) (a : AllocationTarget T) (w : Weight T)
    (t : T.AllocationType) (cov : List Interval) (p : Priority) :
    s.permits a w ⟨t, .spill (freshSlot T t s.usedSlots), cov⟩ p := by
  refine (Bool.and_eq_true _ _).mpr ⟨by simp [canonicalPlacement], ?_⟩
  apply List.all_eq_true.mpr
  intro j hj
  apply List.all_eq_true.mpr
  intro e he
  let inc : Occupant T := ⟨t, .spill (freshSlot T t s.usedSlots), cov⟩
  have no : e.victim a inc bs[j].occurrences = false := by
    unfold SliceEntry.victim
    unfold SliceEntry.occupant
    cases h : e.1.location with
    | none => rfl
    | some loc =>
      cases loc with
      | physical => rfl
      | spill id =>
        have mem : e.1 ∈ s.slices j := by
          rw [← SliceEntry.fst_entries (s.slices j)]
          exact List.mem_map_of_mem he
        have used : id ∈ s.usedSlots :=
          List.mem_flatMap.mpr ⟨j, hj, List.mem_filterMap.mpr ⟨_, mem, by simp [h]⟩⟩
        have ne : freshSlot T t s.usedSlots ≠ id :=
          fun eq => freshSlot_not_mem T t s.usedSlots (eq.symm ▸ used)
        simp [inc, SliceEntry.atLocation, Occupant.conflicts, Location.interferes, ne]
  simp [inc] at no
  simp [no]

end Assignment

namespace ReferenceStrategy

theorem drop_entries {xs : List (Slice T ty)} (n : Nat) :
    (Slice.withOutgoing xs).drop n = Slice.withOutgoing (xs.drop n) := by
  induction n generalizing xs with
  | zero => rfl
  | succ n ih =>
    cases xs with
    | nil => simp [Slice.withOutgoing]
    | cons x xs => exact ih

variable {x : Slice T bs[sl.bundle].allocationType}
  {rest : List (Slice T bs[sl.bundle].allocationType)}

theorem place_failed (row : (s.slices sl.bundle).drop sl.index = x :: rest)
    (pending : x.location = none) (loc : Location T bs[sl.bundle].allocationType) :
    s.tryStep a w sl (.place loc) = none ↔
      ¬ (x.accepts a bs[sl.bundle].occurrences loc ∧
        s.permits a w ⟨_, loc, x.coverage bs[sl.bundle].occurrences
          (x.outgoing (rest.head?.bind Slice.incoming))⟩
          (x.priority w bs[sl.bundle].occurrences (x.outgoing (rest.head?.bind Slice.incoming)))) := by
  rw [Assignment.tryStep_failed_iff]
  simp only [Assignment.applyAction, Assignment.place, Assignment.entries, drop_entries, row,
    Slice.withOutgoing, pending, SliceEntry.atLocation, Option.isNone_none, Bool.true_and,
    Bool.and_eq_true]
  split <;> simp_all

theorem split_failed (row : (s.slices sl.bundle).drop sl.index = x :: rest)
    (c : Cut) : s.tryStep a w sl (.split c) = none ↔
      ¬ x.LegalCut bs[sl.bundle].occurrences (x.outgoing (rest.head?.bind Slice.incoming)) c := by
  rw [Assignment.tryStep_failed_iff]
  simp only [Assignment.applyAction, Assignment.split, row]
  split <;> simp_all

/-- The unbounded spill supply needs only one probe. -/
theorem fresh_succeeds (a : AllocationTarget T) (w : Weight T)
    (row : (s.slices sl.bundle).drop sl.index = x :: rest)
    (pending : x.location = none) (can : spillable (x.selected bs[sl.bundle].occurrences)) :
    s.tryStep a w sl (.place (.spill (freshSlot T bs[sl.bundle].allocationType s.usedSlots))) ≠
      none := by
  intro failed
  apply (place_failed row pending _).mp failed
  refine ⟨?_, s.permits_fresh _ _ _ _ _⟩
  refine (Bool.and_eq_true _ _).mpr ⟨Nat.beq_refl _, ?_⟩
  apply List.all_eq_true.mpr
  intro o ho
  have ok := List.all_eq_true.mp can o ho
  cases h : o.requirement <;> simp [LocationRequirement.accepts, h] at ok ⊢

/-- A mandatory singleton accepts either its fixed location or a register
    whose storage occurs in the target enumeration. -/
private theorem representative {scratch : Scratch T} (laws : TargetLaws a scratch)
    {z : Slice T ty} {os : List (Occurrence T ty)} {o : Occurrence T ty}
    (xs : z.selected os = [o]) (valid : o.valid a) (required : spillable [o] = false)
    {loc : Location T ty} (accept : z.accepts a os loc) :
    ∃ l r, loc = .physical l ∧ r ∈ physical a [o] ∧ l.storage = r.storage ∧
      z.accepts a os (.physical r) := by
  cases kind : o.requirement with
  | anyLocation => simp [spillable, kind] at required
  | fixedLocation r =>
    have fixed : a.validFixed r := by
      unfold Occurrence.valid at valid
      simpa [kind] using ((Bool.and_eq_true _ _).mp valid).1
    cases loc with
    | spill => simp [Slice.accepts, xs, kind, LocationRequirement.accepts] at accept
    | physical l =>
      refine ⟨l, r, rfl, by simp [physical, kind], ?_, ?_⟩
      · symm
        simpa [Slice.accepts, xs, kind, LocationRequirement.accepts] using
          ((Bool.and_eq_true _ _).mp accept).2
      · simp [Slice.accepts, xs, kind, LocationRequirement.accepts, fixed]
  | anyRegister =>
    have req := ((Bool.and_eq_true _ _).mp accept).2
    simp only [xs, List.all_cons, List.all_nil, Bool.and_true, kind] at req
    cases loc with
    | spill => contradiction
    | physical l =>
      cases l with
      | stack => contradiction
      | reg r =>
        have mem : T.registerStorage r ∈ a.registerStorage ty := of_decide_eq_true req
        obtain ⟨p, hp, eq⟩ := List.mem_map.mp mem
        refine ⟨.reg r, p, rfl, by simpa [physical, kind] using hp, eq.symm, ?_⟩
        have fixed := laws.candidateValid ty p hp
        obtain ⟨reg, _, rfl⟩ := List.mem_map.mp hp
        simp only [ProgramLocation.storage] at eq
        simp [Slice.accepts, xs, kind, fixed, LocationRequirement.accepts, eq, mem]

private theorem no_placement {scratch : Scratch T} (laws : TargetLaws a scratch)
    (wf : WellFormedBundle a bs[sl.bundle])
    (row : (s.slices sl.bundle).drop sl.index = x :: rest) (pending : x.location = none)
    {o : Occurrence T bs[sl.bundle].allocationType}
    (xs : x.selected bs[sl.bundle].occurrences = [o]) (required : spillable [o] = false)
    (tried : ∀ r ∈ physical a [o], s.tryStep a w sl (.place (.physical r)) = none)
    (loc : Location T bs[sl.bundle].allocationType) :
    s.tryStep a w sl (.place loc) = none := by
  apply (place_failed row pending loc).mpr
  rintro ⟨accept, ok⟩
  have mem : o ∈ x.selected bs[sl.bundle].occurrences := by rw [xs]; simp
  have valid := wf.occurrence_valid (List.mem_of_mem_drop (List.mem_of_mem_take mem))
  obtain ⟨l, r, rfl, hr, eq, good⟩ := representative laws xs valid required accept
  rw [Assignment.permits_same_storage eq] at ok
  exact (place_failed row pending _).mp (tried r hr) ⟨good, ok⟩

/-- Failure of the finite probes rules out all actions for this pending
    slice and isolates the single occurrence that needs a placement.
    Neither conclusion requires feasibility of the original problem. -/
theorem probe_complete {scratch : Scratch T} (laws : TargetLaws a scratch)
    (wf : WellFormedBundle a bs[sl.bundle]) (valid : s.Valid a)
    (unassigned : s.Unassigned sl) (failed : probe a w s sl = none) :
    (¬ Nonempty (PermittedStep a w s sl)) ∧
      ∃ x rest o, (s.slices sl.bundle).drop sl.index = x :: rest ∧
        x.location = none ∧ x.selected bs[sl.bundle].occurrences = [o] ∧
        spillable [o] = false ∧
        let out := x.outgoing (rest.head?.bind Slice.incoming)
        x.coverage bs[sl.bundle].occurrences out = [o.minimumCoverage] ∧
        x.rank bs[sl.bundle].occurrences out = o.rank := by
  unfold probe at failed
  unfold Assignment.Unassigned at unassigned
  rw [← List.head?_drop] at unassigned
  cases row : (s.slices sl.bundle).drop sl.index with
  | nil => simp [row] at unassigned
  | cons z zs =>
    have pending : z.location = none := by simpa [row] using unassigned
    let os := bs[sl.bundle].occurrences
    let out := z.outgoing (zs.head?.bind Slice.incoming)
    have mem : (z, out) ∈ Slice.withOutgoing (s.slices sl.bundle) := by
      apply List.mem_of_mem_drop (i := sl.index)
      rw [drop_entries, row]
      exact List.mem_cons_self
    have partition := valid.1 sl.bundle
    simp only [row] at failed
    split at failed
    · contradiction
    rename_i tried
    split at failed
    · rename_i can
      exact False.elim (fresh_succeeds a w row pending can failed)
    rename_i required
    have no : z.splittable os out = false := by
      unfold Slice.splittable
      cases found : z.findCut os out with
      | none => rfl
      | some c =>
        have rejected := Option.bind_eq_none_iff.mp failed c found
        exact False.elim ((split_failed row c).mp rejected
          (partition.findCut_legal mem pending found))
    have ne : z.beginIdx < z.endIdx := by
      apply Nat.lt_of_not_ge
      intro le
      simp [Slice.selected, Nat.sub_eq_zero_of_le le, spillable] at required
    obtain ⟨o, xs, cov, rank⟩ := partition.mandatory_rank mem ne no
    rw [xs] at required tried
    refine ⟨?_, z, zs, o, rfl, pending, xs, by simpa using required, cov, rank⟩
    apply Assignment.blocked_iff.mpr
    intro act
    apply (Assignment.tryStep_failed_iff act).mp
    cases act with
    | place loc =>
      exact no_placement laws wf row pending xs (by simpa using required)
        (List.findSome?_eq_none_iff.mp tried) loc
    | split c =>
      apply (split_failed row c).mpr
      intro legal
      have yes := (partition.splittable_iff mem pending).mpr ⟨c, legal⟩
      exact Bool.noConfusion (no.symm.trans yes)

def choose {scratch : Scratch T} (laws : TargetLaws a scratch)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (w : Weight T)
    (s : Assignment bs) (valid : s.Valid a) (sl : SliceId bs.size) (pending : s.Unassigned sl) :
    Decision a w s sl :=
  match h : probe a w s sl with
  | some step => .step step
  | none => .blocked (probe_complete laws (wf _ (Array.getElem_mem sl.bundle.isLt)) valid pending h).1

end ReferenceStrategy

def Strategy.reference {scratch : Scratch T} (laws : TargetLaws a scratch)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (w : Weight T) : Strategy a w bs where
  wellFormed := wf
  select s _ := ReferenceStrategy.select s
  choose := ReferenceStrategy.choose laws wf w

end CloverJIT.Allocation
