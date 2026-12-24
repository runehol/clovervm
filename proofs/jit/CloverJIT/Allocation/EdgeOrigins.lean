import CloverJIT.Allocation.SplitOrigins

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {e : BlockEdgeId}

variable (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (part : s.Partitioned) (free : s.ConflictFree a) (done : s.Complete)

/-- Publication keeps exactly the nonidentity bindings of the selected arm. -/
theorem mem_edge_iff {m : Transfer T} :
    m ∈ ((s.publish frame wf packed part done).edges.lookup e).getD [] ↔
      (e, m) ∈ scan.connections.filterMap (Publication.edgeTransfer (s.occurrenceAssignments frame)) ∧
        m.src.storage ≠ m.dst.storage := by
  rw [publish_edge]
  unfold Publication.edgeMove
  rw [← List.filter_filterMap]
  constructor
  · intro mem
    obtain ⟨⟨f, t⟩, bound, eq⟩ := List.mem_filterMap.mp mem
    simp at eq
    obtain ⟨rfl, rfl⟩ := eq
    obtain ⟨mem, ne⟩ := List.mem_filter.mp bound
    exact ⟨mem, of_decide_eq_true ne⟩
  · rintro ⟨bound, ne⟩
    exact List.mem_filterMap.mpr ⟨(e, m), List.mem_filter.mpr ⟨bound, decide_eq_true ne⟩,
      by simp⟩

/-- A retained binding reads the incoming source. For an omitted identity,
    destination uniqueness before filtering excludes every other writer. -/
theorem edge_origin {m : Transfer T}
    (bound : (e, m) ∈ scan.connections.filterMap
      (Publication.edgeTransfer (s.occurrenceAssignments frame))) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    scheduledEffect (pub.edgeSequence h e) m.dst.storage = .program m.src.storage := by
  intro pub h
  have shape := Publication.edgeSequence_exact h e
  by_cases identity : m.src.storage = m.dst.storage
  · rw [identity]
    apply Publication.effect_of_unwritten shape
    intro n written eq
    obtain ⟨other, ne⟩ := (mem_edge_iff wf packed part done).mp written
    have unique := Publication.edgeKeys_nodup wf packed part done
      (originKeys_nodup part free packed.valid target laws)
    have same := same_key unique other bound (Prod.ext rfl eq)
    cases (Prod.mk.inj same).2
    exact ne identity
  · exact Publication.effect_of_written shape
      ((mem_edge_iff wf packed part done).mpr ⟨bound, identity⟩)

/-- Each supplied argument–parameter pair is satisfied in the state after
    the selected edge. All arguments read the state after common exit moves. -/
theorem edge_binding_effect {arg : Nat} {param : InstructionId}
    (binding : Connection.blockEdge e arg param ∈ scan.connections)
    {V : Type} (before : AnyStorage T → V) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    ∃ t, ∃ src dst : ProgramLocation T t,
      pub.occurrences.lookup (.edgeArgument e arg) = some ⟨t, src⟩ ∧
      pub.occurrences.lookup (.result param) = some ⟨t, dst⟩ ∧
      execute before (ofSchedule (pub.edgeSequence h e)) (.program dst.storage) =
        before (.program src.storage) := by
  intro pub h
  obtain ⟨t, src, dst, left, right, resolved⟩ :=
    Publication.edgeTransfer_binding done part packed (wf.2.2.1 _ binding) frame
  refine ⟨t, src, dst, left, right, ?_⟩
  rw [execute_eq_origin]
  exact congrArg before (edge_origin target laws wf packed part free done (e := e)
    (m := ⟨t, dst, src⟩) (List.mem_filterMap.mpr ⟨_, binding, resolved⟩))

end CloverJIT.Allocation.Assignment
