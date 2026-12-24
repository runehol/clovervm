import CloverJIT.Allocation.ReferenceStrategyProofs

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {a : AllocationTarget T}
  {bs : Array (Bundle T)} {s : Assignment bs} {sl : SliceId bs.size} {w : Weight T}

/-- A physical choice is identified by storage, regardless of access spelling. -/
def Location.key : Location T ty → T.ProgramStorage ⊕ SpillSlotId
  | .physical l => .inl l.storage
  | .spill id => .inr id

def Action.placementKey : Action T ty → Option (T.ProgramStorage ⊕ SpillSlotId)
  | .place loc => some loc.key
  | .split _ => none

namespace Assignment

/-- Only the exhaustive strategy restricts the name of a newly introduced slot. -/
def CanonicalPlacement (s : Assignment bs) : Location T ty → Prop
  | .physical _ => True
  | .spill id => id ∈ s.usedSlots ∨ id = freshSlot T ty s.usedSlots

private def candidates (s : Assignment bs) (a : AllocationTarget T)
    (xs : List (Occurrence T ty)) : List (Location T ty) :=
  let physical := (ReferenceStrategy.physical a xs).map Location.physical
  if ReferenceStrategy.spillable xs then
    let used := s.usedSlots
    let slots := (used.filter fun id => id.size == T.width ty).eraseDups
    physical ++ (slots ++ [freshSlot T ty used]).map Location.spill
  else physical

/-- Keep the checked successors so the search need not execute Place twice. -/
def legalPlacements (s : Assignment bs) (a : AllocationTarget T) (w : Weight T)
    (sl : SliceId bs.size) : List (PermittedStep a w s sl) :=
  match (s.slices sl.bundle).drop sl.index with
  | [] => []
  | x :: _ =>
    (s.candidates a (x.selected bs[sl.bundle].occurrences)).filterMap fun loc =>
      s.tryStep a w sl (.place loc)

theorem legalPlacements_sound {step : PermittedStep a w s sl}
    (h : step ∈ s.legalPlacements a w sl) :
    ∃ loc, step.action = .place loc ∧ s.CanonicalPlacement loc := by
  unfold legalPlacements at h
  split at h
  · contradiction
  obtain ⟨loc, mem, ok⟩ := List.mem_filterMap.mp h
  refine ⟨loc, tryStep_action ok, ?_⟩
  cases loc with
  | physical => trivial
  | spill id =>
    unfold candidates at mem
    split at mem <;> simp at mem
    exact mem.imp_left And.left

private theorem same_kind {scratch : Scratch T} (laws : TargetLaws a scratch)
    {l r : ProgramLocation T ty} (eq : l.storage = r.storage) :
    (match l with | .reg _ => True | .stack _ => False) ↔
    (match r with | .reg _ => True | .stack _ => False) := by
  have same : a.interferes (.program l.storage) (.program r.storage) := eq ▸ laws.refl _
  cases l <;> cases r <;> simp
  · exact False.elim (laws.registerStack _ _ same)
  · exact False.elim (laws.registerStack _ _ (laws.symm _ _ same))

private theorem replace_access {scratch : Scratch T} (laws : TargetLaws a scratch)
    {x : Slice T ty} {os : List (Occurrence T ty)} {l r : ProgramLocation T ty}
    (ok : x.accepts a os (.physical l)) (eq : l.storage = r.storage) (valid : a.validFixed r) :
    x.accepts a os (.physical r) := by
  have kind := same_kind laws eq
  cases l <;> cases r <;> simp at kind
  all_goals
    simp only [Slice.accepts, Bool.and_eq_true, List.all_eq_true] at ok ⊢
    simp only [ProgramLocation.storage] at eq
    refine ⟨⟨valid, by simpa only [← eq] using ok.1.2⟩, ?_⟩
    intro o ho
    have req := ok.2 o ho
    cases h : o.requirement with
    | anyLocation => rfl
    | anyRegister =>
      rw [h] at req
      simp only [LocationRequirement.accepts, eq] at req ⊢
      exact req
    | fixedLocation y =>
      rw [h] at req
      exact decide_eq_true ((of_decide_eq_true req).trans eq)

private theorem physical_representative {scratch : Scratch T} (laws : TargetLaws a scratch)
    {x : Slice T ty} {os : List (Occurrence T ty)} {l : ProgramLocation T ty}
    (valid : ∀ o ∈ x.selected os, o.valid a)
    (ok : x.accepts a os (.physical l)) :
    ∃ r ∈ ReferenceStrategy.physical a (x.selected os), l.storage = r.storage ∧ a.validFixed r := by
  unfold ReferenceStrategy.physical
  split
  next r found =>
    obtain ⟨pre, o, post, eq, hit, _⟩ := List.findSome?_eq_some_iff.mp found
    have mem : o ∈ x.selected os := by simp [eq]
    have req := List.all_eq_true.mp ((Bool.and_eq_true _ _).mp ok).2 o mem
    have good := ((Bool.and_eq_true _ _).mp (valid o mem)).1
    cases h : o.requirement <;> simp [h] at hit
    subst r
    refine ⟨_, List.mem_singleton_self _, ?_, by simpa only [h] using good⟩
    symm
    simpa [h, LocationRequirement.accepts] using req
  next absent =>
    have no := List.findSome?_eq_none_iff.mp absent
    have pool := ((Bool.and_eq_true _ _).mp ((Bool.and_eq_true _ _).mp ok).1).2
    rcases (Bool.or_eq_true _ _).mp pool with reg | fixed
    · cases l with
      | stack => contradiction
      | reg r =>
        have mem : T.registerStorage r ∈ a.registerStorage ty := of_decide_eq_true reg
        obtain ⟨p, hp, eq⟩ := List.mem_map.mp mem
        exact ⟨p, hp, eq.symm, laws.candidateValid _ _ hp⟩
    · obtain ⟨o, ho, fixed⟩ := List.any_eq_true.mp fixed
      have bad := no o ho
      cases h : o.requirement <;> simp [h] at fixed bad

private theorem spill_properties {x : Slice T ty} {os : List (Occurrence T ty)} {id : SpillSlotId}
    (ok : x.accepts a os (.spill id)) :
    id.size = T.width ty ∧ ReferenceStrategy.spillable (x.selected os) := by
  obtain ⟨size, all⟩ := (Bool.and_eq_true _ _).mp ok
  refine ⟨eq_of_beq size, List.all_eq_true.mpr ?_⟩
  intro o ho
  have req := List.all_eq_true.mp all o ho
  cases h : o.requirement <;> simp [h, LocationRequirement.accepts] at req ⊢

/-- Every permitted placement under the fresh-name rule is represented,
    up to physical storage identity. Existing spill IDs are preserved exactly. -/
theorem legalPlacements_complete {scratch : Scratch T} (laws : TargetLaws a scratch)
    (wf : WellFormedBundle a bs[sl.bundle]) (pending : s.Unassigned sl)
    {loc : Location T bs[sl.bundle].allocationType} (canonical : s.CanonicalPlacement loc)
    (ok : s.tryStep a w sl (.place loc) ≠ none) :
    ∃ step ∈ s.legalPlacements a w sl, step.action.placementKey = some loc.key := by
  unfold Unassigned at pending
  rw [← List.head?_drop] at pending
  unfold legalPlacements
  cases row : (s.slices sl.bundle).drop sl.index with
  | nil => simp [row] at pending
  | cons x rest =>
    have free : x.location = none := by simpa [row] using pending
    have success := Decidable.of_not_not ((mt (ReferenceStrategy.place_failed row free loc).mpr) ok)
    suffices ∃ r ∈ s.candidates a (x.selected bs[sl.bundle].occurrences),
        r.key = loc.key ∧ s.tryStep a w sl (.place r) ≠ none by
      obtain ⟨r, mem, eq, yes⟩ := this
      obtain ⟨step, hit⟩ := Option.isSome_iff_exists.mp (Option.isSome_iff_ne_none.mpr yes)
      exact ⟨step, List.mem_filterMap.mpr ⟨r, mem, hit⟩, by rw [tryStep_action hit]; exact congrArg some eq⟩
    cases loc with
    | spill id =>
      obtain ⟨size, can⟩ := spill_properties success.1
      refine ⟨.spill id, ?_, rfl, ok⟩
      simp only [candidates, ite_eq_left can]
      simp [size]
      exact canonical
    | physical l =>
      have valid := fun o (h : o ∈ x.selected bs[sl.bundle].occurrences) =>
        wf.occurrence_valid (List.mem_of_mem_drop (List.mem_of_mem_take h))
      obtain ⟨r, mem, eq, good⟩ := physical_representative laws valid success.1
      refine ⟨.physical r, ?_, congrArg Sum.inl eq.symm, ?_⟩
      · unfold candidates
        split <;> simp <;> exact mem
      · intro failed
        apply (ReferenceStrategy.place_failed row free _).mp failed
        refine ⟨replace_access laws success.1 eq good, ?_⟩
        rw [← permits_same_storage eq]
        exact success.2

private theorem candidates_distinct {scratch : Scratch T} (laws : TargetLaws a scratch)
    (xs : List (Occurrence T ty)) :
    (s.candidates a xs).Pairwise (fun l r => l.key ≠ r.key) := by
  have phys : ((ReferenceStrategy.physical a xs).map ProgramLocation.storage).Nodup := by
    unfold ReferenceStrategy.physical
    split
    · simp
    · exact laws.distinct _
  have distinct : ((ReferenceStrategy.physical a xs).map Location.physical).Pairwise
      (fun l r => l.key ≠ r.key) := by
    simpa only [List.pairwise_map, Location.key, ne_eq, Sum.inl.injEq] using
      (show List.Pairwise (· ≠ ·) _ from phys)
  unfold candidates
  split
  · rw [List.pairwise_append]
    refine ⟨distinct, ?_, ?_⟩
    · simp only [List.pairwise_map, Location.key, ne_eq, Sum.inr.injEq]
      rw [List.pairwise_append]
      refine ⟨eraseDups_nodup _, by simp, ?_⟩
      intro id mem fresh hf eq
      obtain rfl := List.mem_singleton.mp hf
      exact freshSlot_not_mem T ty s.usedSlots (eq ▸ (List.mem_filter.mp (List.mem_eraseDups.mp mem)).1)
    · intro l hl r hr
      obtain ⟨_, _, rfl⟩ := List.mem_map.mp hl
      obtain ⟨_, _, rfl⟩ := List.mem_map.mp hr
      simp [Location.key]
  · exact distinct

theorem legalPlacements_nodup {scratch : Scratch T} (laws : TargetLaws a scratch)
    (s : Assignment bs) (w : Weight T) (sl : SliceId bs.size) :
    ((s.legalPlacements a w sl).map (fun step => step.action.placementKey)).Nodup := by
  unfold legalPlacements
  split
  · simp
  rw [List.Nodup, List.pairwise_map, List.pairwise_filterMap]
  apply (candidates_distinct laws _).imp
  intro l r ne u hu v hv
  rw [tryStep_action hu, tryStep_action hv]
  exact fun eq => ne (Option.some.inj eq)

end Assignment
end CloverJIT.Allocation
