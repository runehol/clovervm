import CloverJIT.Allocation.BlockPlacement
import CloverJIT.Allocation.Completion

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {scratch : Scratch T}
  {scan : LiveRangeScan T} {frame : FrameLayout T} {w : Weight T}
  {bs : Array (Bundle T)} {s : Assignment bs}

/-- Each materialized block refines the parallel schedule published for
    that block, including the complete sequence on each outgoing arm. -/
theorem Assignment.materialize_sound (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    (blocks : List BlockShape)
    (aligned : ∀ (i : Nat) (b : BlockShape), blocks[i]? = some b →
      b.MatchesExit scan ((blocks.take i).map BlockShape.width).sum) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    ∀ placed ∈ pub.placeBlocks h blocks,
      Block.Refines (Block.map ofSchedule (schedule placed))
        (Block.map (ofCopies scratch) (materialize placed)) := by
  intro pub h placed mem
  exact CloverJIT.materialize_sound target.scratchSafe target.refl placed
    (placeBlocks_validSchedule target laws wf packed valid done blocks aligned placed mem)

/-- Any permitted strategy completes on a feasible scan. The trace replays
    to the same assignment used for frame layout, publication and lowering. -/
theorem allocation_materialize_sound (target : TargetLaws a scratch)
    (wf : WellFormed a scan) (feasible : Feasible a scan) (requests : List MergeRequest)
    (strategy : Strategy a w (pack scan requests))
    (laws : FrameLayoutLaws a (strategy.run target).assignment frame)
    (blocks : List BlockShape)
    (aligned : ∀ (i : Nat) (b : BlockShape), blocks[i]? = some b →
      b.MatchesExit scan ((blocks.take i).map BlockShape.width).sum) :
    let r := strategy.run target
    r.outcome = .complete ∧ replay a w r.trace = some r.assignment ∧
    ∃ (valid : r.assignment.Valid a) (done : r.assignment.Complete),
      let packed := pack_correct a scan wf requests
      let pub := r.assignment.publish frame wf packed valid.1 done
      let h := Assignment.publish_unique target laws wf packed valid.1 valid.2.2 done
      ∀ placed ∈ pub.placeBlocks h blocks,
        Block.Refines (Block.map ofSchedule (schedule placed))
          (Block.map (ofCopies scratch) (materialize placed)) := by
  obtain ⟨complete, valid, done, replayed⟩ :=
    allocation_complete target wf feasible requests strategy
  exact ⟨complete, replayed, valid, done, Assignment.materialize_sound target laws wf
    (pack_correct a scan wf requests) valid done blocks aligned⟩

end CloverJIT.Allocation
