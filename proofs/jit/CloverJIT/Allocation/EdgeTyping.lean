import CloverJIT.Allocation.EdgeValues
import CloverJIT.Allocation.SplitAgreement

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {e : BlockEdgeId} {exit : Position} {σ : Typing T}

/-- One binding locates the exit for the entire arm. For an arm without
    bindings the corresponding universal premise is vacuous. -/
theorem LiveRangeScan.common_exit (wf : WellFormed a scan)
    {b : EdgeBinding} (hb : b ∈ scan.edgeBindings) :
    ∀ c ∈ scan.edgeBindings, c.edge = b.edge → c.exitPosition = b.exitPosition := by
  let R := fun x y : EdgeBinding => x.edge = y.edge → x.exitPosition = y.exitPosition
  have pairs : scan.edgeBindings.Pairwise R :=
    wf.2.2.2.1.imp fun h eq => (h.resolve_left (fun ne => ne eq)).2.2.1
  have both := List.Pairwise.forall_of_forall_of_flip (fun _ _ _ => rfl) pairs
    (pairs.imp fun h eq => (h eq.symm).symm)
  exact fun _ hc => both hc hb

namespace Assignment

variable (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (part : s.Partitioned) (done : s.Complete)
  (atExit : ∀ b ∈ scan.edgeBindings, b.edge = e → b.exitPosition = exit)

include wf packed part done atExit

/-- Every emitted move reads the published argument at the chosen exit. -/
theorem edge_read (agree : s.Agrees frame expectedType σ (Run.availableAfter exit))
    {m : Transfer T} (hm : m ∈ ((s.publish frame wf packed part done).edges.lookup e).getD []) :
    σ (.program m.src.storage) = some m.ty := by
  obtain ⟨c, hc, hit⟩ := List.mem_filterMap.mp ((mem_edge_iff wf packed part done).mp hm).1
  cases c with
  | sameAsInput => contradiction
  | blockEdge f arg param =>
    have valid := wf.2.2.1 _ hc
    obtain ⟨t, src, dst, lookup, _, resolved⟩ :=
      Publication.edgeTransfer_binding done part packed valid frame
    rw [resolved] at hit
    cases hit
    obtain ⟨p, q, _, left, right⟩ := Connection.edge_endpoints valid
    have binding : (⟨e, .edgeArgument e arg, .result param, p, q⟩ : EdgeBinding) ∈ scan.edgeBindings :=
      List.mem_filterMap.mpr ⟨_, hc, by simp [left, right]⟩
    obtain ⟨_, r, hr, u, hu, anchor, pos, use⟩ := LiveRangeScan.edge_argument wf binding
    rw [← atExit _ binding rfl, ← pos] at agree
    obtain ⟨_, _, loc, ty, assigned, read⟩ :=
      use_observes_definition wf packed part done hr hu use agree
    rw [anchor] at assigned
    cases Option.some.inj (assigned.symm.trans lookup)
    exact read.trans (congrArg some ty.symm)

variable (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (free : s.ConflictFree a)

/-- Identity elimination can leave an empty schedule on the selected arm. -/
theorem edge_typing (agree : s.Agrees frame expectedType σ (Run.availableAfter exit)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    TraceReads σ (ofSchedule (pub.edgeSequence h e)) := by
  intro pub h
  exact Publication.traceReads_of_lookup (Publication.edgeSequence_exact h e)
    (fun _ hm => edge_read wf packed part done atExit agree hm)

/-- Validate the original phases before composition can erase reads. -/
theorem exit_edge_typing (before : s.Agrees frame expectedType σ (Run.availableBefore exit)) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    TraceReads σ (ofSchedule (pub.splitSequence h exit ++ pub.edgeSequence h e)) := by
  intro pub h
  obtain ⟨reads, after⟩ := split_typing target laws wf packed part free done before
  rw [ofSchedule, List.map_append, TraceReads.append_iff]
  exact ⟨reads, edge_typing wf packed part done atExit target laws free after⟩

end Assignment
end CloverJIT.Allocation
