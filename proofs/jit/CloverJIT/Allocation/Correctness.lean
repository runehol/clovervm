import CloverJIT.Allocation.Completion
import CloverJIT.Allocation.Provenance

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {scratch : Scratch T}
  {scan : LiveRangeScan T} {frame : FrameLayout T} {w : Weight T}
  {bs : Array (Bundle T)} {s : Assignment bs}

/-- The output contract relative to the scan. For a well-formed scan,
    permutation of the anchors gives exactly one location per occurrence. -/
structure Publication.Correct (pub : Publication T) (a : AllocationTarget T)
    (scan : LiveRangeScan T) : Prop where
  anchors : (pub.occurrences.map Prod.fst).Perm scan.anchors
  locationsLegal : pub.LocationsLegal a scan
  unique : pub.UniqueDestinations
  uses : pub.UsesObserveDefinitions scan unique
  edges : pub.EdgesObserveDefinitions scan unique

/-- Publication depends only on the completed assignment and its invariants,
    independently of which strategy produced it. -/
theorem Assignment.publish_correct (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete) :
    (s.publish frame wf packed valid.1 done).Correct a scan where
  anchors := publishedAnchors done valid.1 packed frame
  locationsLegal := published_locations_legal wf packed valid.1 valid.2.1 done frame
  unique := publish_unique target laws wf packed valid.1 valid.2.2 done
  uses := published_uses_observe_definitions target laws wf packed valid done
  edges := published_edges_observe_definitions target laws wf packed valid done

/-- Any permitted strategy completes on a feasible scan. Replay, physical
    non-interference and publication all refer to the same assignment.
    Relating this to MachineSSA requires a faithful scan and backend. -/
theorem allocation_correct (target : TargetLaws a scratch)
    (wf : WellFormed a scan) (feasible : Feasible a scan) (requests : List MergeRequest)
    (strategy : Strategy a w (pack scan requests))
    (laws : FrameLayoutLaws a (strategy.run target).assignment frame) :
    let r := strategy.run target
    r.outcome = .complete ∧ replay a w r.trace = some r.assignment ∧
    ∃ (valid : r.assignment.Valid a) (done : r.assignment.Complete),
      let packed := pack_correct a scan wf requests
      let pub := r.assignment.publish frame wf packed valid.1 done
      (r.assignment.occupants.map (Occupant.project frame)).Pairwise
        (fun x y => x.conflicts a y = false) ∧ pub.Correct a scan := by
  obtain ⟨complete, valid, done, replayed⟩ := allocation_complete target wf feasible requests strategy
  exact ⟨complete, replayed, valid, done, valid.2.2.project target laws,
    Assignment.publish_correct target laws wf (pack_correct a scan wf requests) valid done⟩

end CloverJIT.Allocation
