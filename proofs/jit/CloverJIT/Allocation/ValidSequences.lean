import CloverJIT.Allocation.IncomingTyping
import CloverJIT.InferenceProofs

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T}
  (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (valid : s.Valid a) (done : s.Complete)

/-- A split boundary supplies a valid materializer sequence, even when empty. -/
theorem split_validSequence (p : Position) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    ValidSequence a.interferes (pub.splitSequence h p) := by
  intro pub h
  exact ⟨split_typeConsistent target laws wf packed valid.1 valid.2.2 done p,
    compatibleSequence target laws valid.2.1 wf packed valid.1 done
      (Publication.contains_splitSequence h p)⟩

/-- Validate the entire sequence for the selected arm before composition. -/
theorem exit_edge_validSequence (exit : Position) (e : BlockEdgeId)
    (atExit : ∀ b ∈ scan.edgeBindings, b.edge = e → b.exitPosition = exit) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    ValidSequence a.interferes (pub.splitSequence h exit ++ pub.edgeSequence h e) :=
  ⟨exit_edge_typeConsistent target laws wf packed valid.1 valid.2.2 done exit e atExit,
    compatibleExitEdge target laws wf packed valid done exit e⟩

end CloverJIT.Allocation.Assignment
