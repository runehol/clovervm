import CloverJIT.Allocation.SplitOrigins

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {p : Position} {V : Type}
  {values : OccurrenceAnchor → V} {physical : AnyStorage T → V}

/-- At one split boundary, executing the published parallel transfers
    preserves agreement with the current execution of each definition.
    A definition starting at p becomes available only after it executes. -/
theorem Assignment.split_preserves_agreement (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned)
    (free : s.ConflictFree a) (done : s.Complete)
    (before : s.Agrees frame values physical (Run.availableBefore p)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    s.Agrees frame values (execute physical (ofSchedule (pub.splitSequence h p)))
      (Run.availableAfter p) := by
  intro pub h i x out hx l loc r hr after k q supplier
  rw [execute_eq_origin]
  change physical (scheduledEffect (pub.splitSequence h p) (l.project frame).storage) = values k
  rcases after.2.2 with start | inc
  · rw [continuing_origin target laws wf packed part free done hx loc hr start after.2.1]
    exact before i x out hx l loc r hr ⟨start, Nat.le_of_lt after.2.1⟩ k q supplier
  · have incoming := (part i).incoming_origin hx hr inc
    obtain ⟨src, last, key, pos, source, mem, hl, available, supplied, receivers⟩ :=
      (part i).split_suppliers (packed.valid _ (Array.getElem_mem i.isLt))
        ((part i).member_endpoints hx).1 incoming
    obtain ⟨fromLoc, assigned⟩ := Option.isSome_iff_exists.mp
      (complete_iff.mp done i src ((part i).member_endpoints mem).1)
    rw [receiving_origin target laws wf packed part free done hx loc hr inc source assigned]
    -- Incoming runs resolve their supplier at the same slice index.
    obtain ⟨first, _, org, _, same⟩ := receivers x out hx incoming
    rw [Run.supplier, org] at same
    rw [Run.supplier, inc] at supplier
    cases Option.some.inj (same.symm.trans supplier)
    exact before i src (some p) mem fromLoc assigned last (List.mem_of_getLast? hl)
      available k q supplied

end CloverJIT.Allocation
