import CloverJIT.Allocation.Provenance
import CloverJIT.Allocation.EdgeTyping

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T}

variable (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (part : s.Partitioned) (free : s.ConflictFree a) (done : s.Complete)

theorem split_typeConsistent (p : Position) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    TypeConsistent (pub.splitSequence h p) :=
  ⟨_, (split_typing target laws wf packed part free done
    (state_before_agrees target laws wf packed part free done expectedType (fun _ => none) p)).1⟩

/-- The witness at exit works for every arm, including an empty edge.
    The edge itself reads the typing produced by the exit transfers. -/
theorem exit_edge_typeConsistent (exit : Position) (e : BlockEdgeId)
    (atExit : ∀ b ∈ scan.edgeBindings, b.edge = e → b.exitPosition = exit) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    TypeConsistent (pub.splitSequence h exit ++ pub.edgeSequence h e) :=
  ⟨_, exit_edge_typing wf packed part done atExit target laws free
    (state_before_agrees target laws wf packed part free done expectedType (fun _ => none) exit)⟩

end CloverJIT.Allocation.Assignment
