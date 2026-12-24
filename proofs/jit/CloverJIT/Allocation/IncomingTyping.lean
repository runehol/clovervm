import CloverJIT.Allocation.DefinitionAgreement
import CloverJIT.Allocation.EdgeTyping

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T}

/-- Before a boundary, read the type of the previous position's occupant.
    Scratch and unoccupied storage have no incoming type. -/
def incomingTyping (s : Assignment bs) (frame : FrameLayout T) : Position → Typing T
  | 0, _ => none
  | p + 1, loc =>
    let owner := (List.finRange bs.size).find? fun i =>
      (s.bundleRuns frame i).any fun row =>
        decide (loc = .program row.2 ∧ row.1.interval.contains p)
    owner.map fun i => bs[i].allocationType

/-- A successful lookup and the available run occupy the same storage.
    Non-interference identifies the run, then its origin identifies the bundle. -/
theorem incomingTyping_agrees (part : s.Partitioned) (free : s.ConflictFree a)
    (bundles : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (p : Position) :
    s.Agrees frame expectedType (s.incomingTyping frame p) (Run.availableBefore p) := by
  intro i x out hx loc assigned r hr available k q _
  cases p with
  | zero => exact (Nat.not_lt_zero _ available.1).elim
  | succ p =>
    have here := (r.availableBefore_succ_iff p).mp available
    have member := mem_bundleRuns (frame := frame) hx assigned hr
    rw [incomingTyping]
    cases hit : List.find? _ _ with
    | none =>
      exact (List.find?_eq_none.mp hit i (List.mem_finRange _)
        (List.any_eq_true.mpr ⟨_, member, decide_eq_true ⟨rfl, here⟩⟩)).elim
    | some j =>
      have found := List.find?_some hit
      obtain ⟨⟨t, d⟩, ht, test⟩ := List.any_eq_true.mp found
      obtain ⟨eq, there⟩ := of_decide_eq_true test
      cases eq
      have same := occupyingRun_eq part free bundles target laws
        (mem_assignedRuns hx assigned hr)
        (List.mem_flatMap.mpr ⟨j, List.mem_finRange _, ht⟩) here there
      subst t
      have owner := originKey_owner (originKeys_nodup part free bundles target laws)
        member ht rfl rfl
      subst j
      rfl

variable (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (part : s.Partitioned) (free : s.ConflictFree a) (done : s.Complete)

theorem split_typeConsistent (p : Position) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    TypeConsistent (pub.splitSequence h p) :=
  ⟨s.incomingTyping frame p, (split_typing target laws wf packed part free done
    (incomingTyping_agrees part free packed.valid target laws p)).1⟩

/-- The witness at exit works for every arm, including an empty edge.
    The edge itself reads the typing produced by the exit transfers. -/
theorem exit_edge_typeConsistent (exit : Position) (e : BlockEdgeId)
    (atExit : ∀ b ∈ scan.edgeBindings, b.edge = e → b.exitPosition = exit) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    TypeConsistent (pub.splitSequence h exit ++ pub.edgeSequence h e) :=
  ⟨s.incomingTyping frame exit, exit_edge_typing wf packed part done atExit target laws free
    (incomingTyping_agrees part free packed.valid target laws exit)⟩

end CloverJIT.Allocation.Assignment
