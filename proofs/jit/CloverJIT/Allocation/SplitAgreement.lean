import CloverJIT.Allocation.SplitOrigins

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {p : Position} {V : Type}
  {expected : T.AllocationType → OccurrenceAnchor → V} {physical : AnyStorage T → V}

/-- At one split boundary, executing the published parallel transfers
    preserves agreement with the current execution of each definition.
    A definition starting at p becomes available only after it executes. -/
theorem Assignment.split_preserves_agreement (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned)
    (free : s.ConflictFree a) (done : s.Complete)
    (before : s.Agrees frame expected physical (Run.availableBefore p)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    s.Agrees frame expected (execute physical (ofSchedule (pub.splitSequence h p)))
      (Run.availableAfter p) := by
  intro pub h i x out hx l loc r hr after k q supplier
  rw [execute_eq_origin]
  change physical (scheduledEffect (pub.splitSequence h p) (l.project frame).storage) = expected bs[i].allocationType k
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

/-- Both split and edge lookups yield either no phase or a single parallel
    phase. Every source in the latter reads the same incoming typing. -/
theorem Publication.traceReads_of_lookup {σ : Typing T} {seq : Sequence T}
    {row : Option (List (Transfer T))}
    (shape : seq.map ParallelTransfer.assignments = row.toList)
    (reads : ∀ m ∈ row.getD [], σ (.program m.src.storage) = some m.ty) :
    TraceReads σ (ofSchedule seq) := by
  cases row with
  | none =>
    have empty : seq = [] := by simpa using shape
    rw [empty]
    exact True.intro
  | some moves =>
    obtain ⟨phase, rfl, rfl⟩ := List.map_eq_singleton_iff.mp shape
    refine ⟨?_, True.intro⟩
    intro a ha
    obtain ⟨m, hm, rfl⟩ := List.mem_map.mp ha
    exact reads m hm

/-- Read validation concerns the incoming state. The generic preservation
    theorem supplies type agreement for the state after the phase. -/
theorem Assignment.split_typing (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned)
    (free : s.ConflictFree a) (done : s.Complete) {σ : Typing T}
    (before : s.Agrees frame expectedType σ (Run.availableBefore p)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    let trace := ofSchedule (pub.splitSequence h p)
    TraceReads σ trace ∧
      s.Agrees frame expectedType (execute σ trace) (Run.availableAfter p) := by
  intro pub h trace
  refine ⟨Publication.traceReads_of_lookup (Publication.splitSequence_exact h p) ?_,
    split_preserves_agreement target laws wf packed part free done before⟩
  exact fun _ hm => split_read wf packed part done before hm

end CloverJIT.Allocation
