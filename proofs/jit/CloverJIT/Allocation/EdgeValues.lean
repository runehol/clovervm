import CloverJIT.Allocation.EdgeOrigins
import CloverJIT.Allocation.UseAgreement

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {V : Type} {expected : T.AllocationType → OccurrenceAnchor → V}
  {before : AnyStorage T → V}

/-- Resolve an edge binding back to the scanned use at the common exit.
    This needs no assignment or packing decisions. -/
theorem LiveRangeScan.edge_argument (wf : WellFormed a scan)
    {b : EdgeBinding} (hb : b ∈ scan.edgeBindings) :
    (∃ i id, b.argument = .edgeArgument b.edge i ∧ b.parameter = .result id ∧
      Connection.blockEdge b.edge i id ∈ scan.connections) ∧
    ∃ r ∈ scan.liveRanges, ∃ u ∈ r.occurrences,
      u.anchor = b.argument ∧ u.position = b.exitPosition ∧ u.kind = .use := by
  obtain ⟨c, hc, hit⟩ := List.mem_filterMap.mp hb
  have valid := wf.2.2.1 _ hc
  cases c with
  | sameAsInput => contradiction
  | blockEdge e arg param =>
    obtain ⟨p, q, ty, left, right⟩ := Connection.edge_endpoints valid
    simp [left, right] at hit
    subst b
    obtain ⟨o, anchor, pos, entry⟩ := scan.endpoint_entry left
    obtain ⟨r, hr, row⟩ := List.mem_flatMap.mp entry
    obtain ⟨u, hu, eq⟩ := List.mem_map.mp row
    cases eq
    refine ⟨⟨arg, param, rfl, rfl, hc⟩, r, hr, u, hu, anchor, pos, ?_⟩
    obtain ⟨d, uses, os, defn, ok, _, rest, _⟩ := (wf.1 _ hr).decompose
    rw [os] at hu
    rcases List.mem_cons.mp hu with rfl | hu
    · simp [Occurrence.valid, anchor, defn] at ok
    · exact (rest _ hu).1

/-- Passing arguments on one arm relates two executions. Only the supplied
    parameters are constrained, even when both executions use the same anchors. -/
def LiveRangeScan.EdgeValuesAgree (scan : LiveRangeScan T) (edge : BlockEdgeId)
    (predecessor successor : T.AllocationType → OccurrenceAnchor → V) : Prop :=
  ∀ b ∈ scan.edgeBindings, b.edge = edge →
    ∀ r ∈ scan.liveRanges, b.argument ∈ r.occurrences.map Occurrence.anchor →
      ∀ d, r.occurrences.head? = some d →
        successor r.allocationType b.parameter = predecessor r.allocationType d.anchor

/-- The binding effect establishes that both endpoints have the argument's
    type. At that type the two environments agree independently of anchors. -/
theorem LiveRangeScan.edge_types_agree (scan : LiveRangeScan T) (e : BlockEdgeId) :
    scan.EdgeValuesAgree e expectedType expectedType := by
  intro b _ _ r _ _ d _
  rfl

namespace Assignment

variable (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (part : s.Partitioned) (free : s.ConflictFree a) (done : s.Complete)

/-- The use proof and the edge effect identify the same source by lookup
    of the argument anchor, independently of the parameter's allocation. -/
theorem edge_use_value {e : BlockEdgeId} {arg : Nat} {param : InstructionId}
    {r : LiveRange T} (hr : r ∈ scan.liveRanges)
    {u : Occurrence T r.allocationType} (hu : u ∈ r.occurrences) (use : u.kind = .use)
    (anchor : u.anchor = .edgeArgument e arg)
    (binding : Connection.blockEdge e arg param ∈ scan.connections)
    (agree : s.Agrees frame expected before (Run.availableAfter u.position)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    ∃ d, r.occurrences.head? = some d ∧ ∃ dst : PhysicalLocation T,
      dst.1 = r.allocationType ∧ pub.occurrences.lookup (.result param) = some dst ∧
      execute before (ofSchedule (pub.edgeSequence h e)) (.program dst.2.storage) =
        expected r.allocationType d.anchor := by
  intro pub h
  obtain ⟨d, head, loc, ty, lookup, read⟩ :=
    use_observes_definition wf packed part done hr hu use agree
  obtain ⟨t, src, dst, left, right, effect⟩ :=
    edge_binding_effect target laws wf packed part free done binding before
  rw [anchor] at lookup
  cases Option.some.inj (lookup.symm.trans left)
  exact ⟨d, head, ⟨t, dst⟩, ty, right, effect.trans read⟩

/-- Each supplied parameter receives the value of the definition supplying
    its argument in this execution of the predecessor. The input state
    already includes the common exit transfers. -/
theorem edge_binding_value {b : EdgeBinding} (hb : b ∈ scan.edgeBindings)
    (agree : s.Agrees frame expected before (Run.availableAfter b.exitPosition)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    ∃ r ∈ scan.liveRanges, ∃ u ∈ r.occurrences,
      u.anchor = b.argument ∧ u.position = b.exitPosition ∧ u.kind = .use ∧
      ∃ d, r.occurrences.head? = some d ∧ ∃ dst : PhysicalLocation T,
        dst.1 = r.allocationType ∧ pub.occurrences.lookup b.parameter = some dst ∧
        execute before (ofSchedule (pub.edgeSequence h b.edge)) (.program dst.2.storage) =
          expected r.allocationType d.anchor := by
  obtain ⟨binding, r, hr, u, hu, anchor, pos, use⟩ := LiveRangeScan.edge_argument wf hb
  obtain ⟨i, id, arg, param, supplied⟩ := binding
  rw [← pos] at agree
  refine ⟨r, hr, u, hu, anchor, pos, use, ?_⟩
  rw [param]
  exact edge_use_value target laws wf packed part free done hr hu use (anchor.trans arg) supplied agree

/-- Parameter agreement follows for each supplied binding independently of
    whether the scanner supplied every live-in value at the successor. -/
theorem edge_parameter_agreement {b : EdgeBinding} (hb : b ∈ scan.edgeBindings)
    {successor : T.AllocationType → OccurrenceAnchor → V}
    (passing : scan.EdgeValuesAgree b.edge expected successor)
    (agree : s.Agrees frame expected before (Run.availableAfter b.exitPosition)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    ∃ dst : PhysicalLocation T, pub.occurrences.lookup b.parameter = some dst ∧
      execute before (ofSchedule (pub.edgeSequence h b.edge)) (.program dst.2.storage) =
        successor dst.1 b.parameter := by
  obtain ⟨r, hr, u, hu, anchor, _, _, d, head, dst, ty, hit, read⟩ :=
    edge_binding_value target laws wf packed part free done hb agree
  have value := passing b hb rfl r hr (List.mem_map.mpr ⟨u, hu, anchor⟩) d head
  exact ⟨dst, hit, (read.trans value.symm).trans (congrArg (fun t => successor t b.parameter) ty.symm)⟩

end Assignment
end CloverJIT.Allocation
