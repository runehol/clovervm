import CloverJIT.Allocation.RegisterProgress
import CloverJIT.Allocation.Loop

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {scratch : Scratch T}
  {scan : LiveRangeScan T} {bs : Array (Bundle T)} {s : Assignment bs}
  {sl : SliceId bs.size} {w : Weight T}

/-- The reference probe witnesses existence. Its selection and placement
    preferences impose no restriction on the strategy that runs. -/
theorem Assignment.progress (laws : TargetLaws a scratch) (packed : PackingCorrect a scan bs)
    (feasible : Feasible a scan) (valid : s.Valid a) (pending : s.Unassigned sl) :
    Nonempty (PermittedStep a w s sl) := by
  cases found : ReferenceStrategy.probe a w s sl with
  | some step => exact ⟨step⟩
  | none =>
    obtain ⟨blocked, x, rest, o, row, free, xs, required, cov, rank⟩ :=
      ReferenceStrategy.probe_complete laws
        (packed.valid _ (Array.getElem_mem sl.bundle.isLt)) valid pending found
    have failed (act : Action T bs[sl.bundle].allocationType) :=
      (tryStep_failed_iff act).mpr (blocked_iff.mp blocked act)
    cases req : o.requirement with
    | anyLocation => simp [ReferenceStrategy.spillable, req] at required
    | anyRegister =>
      obtain ⟨r, success⟩ :=
        exists_register_placement laws packed feasible valid pending w row req xs cov rank
      exact False.elim (success (failed _))
    | fixedLocation l =>
      have get : (s.slices sl.bundle)[sl.index]? = some x := by rw [← List.head?_drop, row]; rfl
      have has : o ∈ x.selected bs[sl.bundle].occurrences := by rw [xs]; exact List.mem_cons_self
      have owns : s.Owns sl o.anchor := ⟨x, get, List.mem_map_of_mem has⟩
      have scanned := valid.1.mem_scan packed (List.mem_of_getElem? get) has
      have ok := (packed.valid _ (Array.getElem_mem sl.bundle.isLt)).occurrence_valid
        (List.mem_of_mem_drop (List.mem_of_mem_take has))
      have allowed : a.validFixed l := by
        simpa only [req] using (Bool.and_eq_true _ _).mp ok |>.1
      apply False.elim
      apply (ReferenceStrategy.place_failed row free (.physical l)).mp (failed _)
      constructor
      · unfold Slice.accepts
        rw [xs]
        simp [req, allowed, LocationRequirement.accepts]
      · unfold Slice.priority
        rw [cov, rank]
        rw [show o.rank = 3 by simp [Occurrence.rank, req]]
        exact permits_fixed laws packed feasible valid pending owns scanned req w

/-- The loop's failure certificate contradicts progress on the very slice
    the strategy selected. Neither fairness nor a particular weight is needed. -/
theorem Strategy.run_complete (strategy : Strategy a w bs) (laws : TargetLaws a scratch)
    (packed : PackingCorrect a scan bs) (feasible : Feasible a scan) :
    (strategy.run laws).outcome = .complete := by
  have correct := strategy.run_correct laws
  have justified := correct.justified
  cases eq : (strategy.run laws).outcome with
  | complete => rfl
  | blocked id =>
    rw [eq] at justified
    obtain ⟨pending, blocked⟩ := justified
    exact False.elim (blocked (Assignment.progress laws packed feasible correct.valid pending))

/-- From the scanned problem through packing and assignment, for any
    merge requests and permitted strategy. Publication is a separate step. -/
theorem allocation_complete (laws : TargetLaws a scratch) (wf : WellFormed a scan)
    (feasible : Feasible a scan) (requests : List MergeRequest)
    (strategy : Strategy a w (pack scan requests)) :
    let r := strategy.run laws
    r.outcome = .complete ∧ r.assignment.Valid a ∧ r.assignment.Complete ∧
      replay a w r.trace = some r.assignment := by
  have correct := strategy.run_correct laws
  have done := strategy.run_complete laws (pack_correct a scan wf requests) feasible
  have complete := correct.justified
  rw [done] at complete
  exact ⟨done, correct.valid, complete, correct.replayed⟩

end CloverJIT.Allocation
