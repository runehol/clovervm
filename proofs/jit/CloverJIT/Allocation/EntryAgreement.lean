import CloverJIT.Allocation.DefinitionAgreement
import CloverJIT.Allocation.EdgeValues
import CloverJIT.Allocation.EntryOrigins

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T}

theorem selected_definition (part : s.Partitioned) {i : Fin bs.size}
    {x : Slice T bs[i].allocationType} {out : Option Position}
    {r : Run} {k : OccurrenceAnchor} {q : Position}
    (mem : (x, out) ∈ Slice.withOutgoing (s.slices i))
    (hr : r ∈ x.runs bs[i].occurrences out) (org : r.origin = .definition k q) :
    ∃ o ∈ x.selected bs[i].occurrences, o.kind = .defn ∧ o.anchor = k ∧ o.position = q := by
  have present := List.mem_map_of_mem (f := Run.origin) hr
  rw [org, (part i).origins mem] at present
  rcases List.mem_append.mp present with incoming | defs
  · simp at incoming
  obtain ⟨o, ho, eq⟩ := List.mem_filterMap.mp defs
  unfold Occurrence.definitionOrigin at eq
  split at eq
  · rename_i kind
    cases eq
    exact ⟨o, ho, kind, rfl, rfl⟩
  · contradiction

/-- A run starting with a definition belongs to the slice that publishes
    the definition's location. An incoming transfer cannot be its origin. -/
theorem lookup_definition_origin (done : s.Complete) (part : s.Partitioned)
    (packed : PackingCorrect a scan bs) {i : Fin bs.size}
    {x : Slice T bs[i].allocationType} {out : Option Position}
    {loc : Location T bs[i].allocationType} {r : Run} {k : OccurrenceAnchor} {q : Position}
    (mem : (x, out) ∈ Slice.withOutgoing (s.slices i)) (assigned : x.location = some loc)
    (hr : r ∈ x.runs bs[i].occurrences out) (org : r.origin = .definition k q)
    (frame : FrameLayout T) :
    (s.occurrenceAssignments frame).lookup k =
      some ⟨bs[i].allocationType, loc.project frame⟩ := by
  obtain ⟨o, ho, _, rfl, _⟩ := selected_definition part mem hr org
  exact lookup_occurrence done part packed ((part i).member_endpoints mem).1 ho assigned frame

/-- After the common exit transfers, executing the selected edge establishes
    agreement before the first instruction's transfers in the successor.
    The edge itself supplies the parameters, including on a backedge. -/
theorem successor_entry_agreement (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    {e : BlockEdgeId} {exit entry : Position} (complete : scan.EntryComplete e exit entry)
    {V : Type} {predecessor successor : T.AllocationType → OccurrenceAnchor → V} {before : AnyStorage T → V}
    (passing : scan.EdgeValuesAgree e predecessor successor)
    (agree : s.Agrees frame predecessor before (Run.availableAfter exit)) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    s.Agrees frame successor (execute before (ofSchedule (pub.edgeSequence h e)))
      (Run.availableBefore (entry + 1)) := by
  intro pub h i x out mem loc assigned r hr available k q supply
  have here := (r.availableBefore_succ_iff entry).mp available
  obtain ⟨arg, param, binding, org⟩ := ValidPartition.entry_origin wf packed complete
    (Array.getElem_mem i.isLt) (valid.1 i) mem hr here
  obtain ⟨dst, hit, read⟩ := edge_parameter_agreement target laws wf packed
    valid.1 valid.2.2 done binding passing agree
  have lookup := lookup_definition_origin done valid.1 packed mem assigned hr org frame
  cases Option.some.inj (hit.symm.trans lookup)
  rw [Run.supplier, org] at supply
  cases supply
  exact read

/-- On every complete edge, the successor inherits type agreement from
    the state after the common exit transfers. -/
theorem successor_entry_typing (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    {e : BlockEdgeId} {exit entry : Position} (complete : scan.EntryComplete e exit entry)
    {σ : Typing T} (agree : s.Agrees frame expectedType σ (Run.availableAfter exit)) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    s.Agrees frame expectedType (execute σ (ofSchedule (pub.edgeSequence h e)))
      (Run.availableBefore (entry + 1)) :=
  successor_entry_agreement target laws wf packed valid done complete (scan.edge_types_agree e) agree

end CloverJIT.Allocation.Assignment
