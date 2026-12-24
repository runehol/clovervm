import CloverJIT.Allocation.EntryAgreement
import CloverJIT.Allocation.Materialization
import CloverJIT.Allocation.UseAgreement
import CloverJIT.Allocation.DefinitionAgreement

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {V : Type} {expected : T.AllocationType → OccurrenceAnchor → V}
  {before : AnyStorage T → V}

/-- Agreement observes only program storage. Scratch contents may differ. -/
theorem Assignment.Agrees.of_refines {parallel sequential : Trace T} {available : Run → Prop}
    (refines : Refines parallel sequential)
    (agree : s.Agrees frame expected (execute before parallel) available) :
    s.Agrees frame expected (execute before sequential) available := by
  intro i x out mem loc assigned r hr avail k q supply
  rw [← refines.values]
  exact agree i x out mem loc assigned r hr avail k q supply

/-- A present schedule position has a corresponding list of sequential
    copies, even if composition eliminates all moves. -/
theorem copies_at {placed : AllocatedBlock T} {pos : CloverJIT.Position} {seq : Sequence T}
    (sound : Block.Refines (Block.map ofSchedule (schedule placed))
      (Block.map (ofCopies scratch) (materialize placed)))
    (hit : (schedule placed).atPosition pos = some seq) :
    ∃ copies, (materialize placed).atPosition pos = some copies ∧
      Refines (ofSchedule seq) (ofCopies scratch copies) := by
  have rel := sound.2 pos
  rw [Block.atPosition_map, Block.atPosition_map, hit] at rel
  cases h : (materialize placed).atPosition pos with
  | none => rw [h] at rel; cases rel
  | some copies =>
    rw [h] at rel
    cases rel with
    | some proof => exact ⟨copies, rfl, proof⟩

/-- The terminator follows the last body instruction, including in an empty block. -/
def BlockShape.instructionPosition (b : BlockShape) (i : Nat) : CloverJIT.Position :=
  if i = b.body.length then .beforeTerminator else .body i

namespace Assignment

variable (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (valid : s.Valid a) (done : s.Complete)

theorem materialized_instruction_agreement (start : Position) (b : BlockShape)
    (aligned : b.MatchesExit scan start) (i : Nat) (bound : i ≤ b.body.length)
    (agree : s.Agrees frame expected before (Run.availableBefore (start + 2 * (i + 1)))) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    let placed := pub.placeBlock h start b
    ∃ copies, (materialize placed).atPosition (b.instructionPosition i) = some copies ∧
      s.Agrees frame expected (execute before (ofCopies scratch copies))
        (Run.availableAfter (start + 2 * (i + 1))) := by
  intro pub h placed
  have hit : (schedule placed).atPosition (b.instructionPosition i) =
      some (pub.splitSequence h (start + 2 * (i + 1))) := by
    rw [Publication.placeBlock_at]
    rcases Nat.eq_or_lt_of_le bound with rfl | lt
    · simp [BlockShape.instructionPosition]
    · simp [BlockShape.instructionPosition, Nat.ne_of_lt lt, List.getElem?_eq_getElem lt]
  have sound := CloverJIT.materialize_sound target.scratchSafe target.refl placed
    (placeBlock_validSchedule target laws wf packed valid done start b aligned)
  obtain ⟨copies, found, refines⟩ := copies_at sound hit
  exact ⟨copies, found, Agrees.of_refines refines
    (split_preserves_agreement target laws wf packed valid.1 valid.2.2 done agree)⟩

include target laws packed valid in
/-- No transfer starts at Late. Early definitions are the only intervening writes. -/
theorem late_agreement {p : Position} {after : AnyStorage T → V}
    (even : p % 2 = 0) (agree : s.Agrees frame expected before (Run.availableAfter p))
    (defs : s.DefinitionsApplied frame p expected before after) :
    s.Agrees frame expected after (Run.availableAfter (p + 1)) := by
  have nextAgree := definitions_preserve_agreement valid.1 valid.2.2 packed.valid target laws agree defs
  intro i x out mem loc assigned r hr available k q supply
  apply nextAgree i x out mem loc assigned r hr _ k q supply
  refine ⟨?_, Nat.le_of_lt available.2.1⟩
  rcases available.2.2 with prior | inc
  · exact prior
  have incoming := (valid.1 i).incoming_origin mem hr inc
  have parity := ((valid.1 i).2.2.2.1 x ((valid.1 i).member_endpoints mem).1).2
    (p + 1) (by simp [incoming])
  simp [Nat.add_mod, even] at parity

/-- At Early a use reads the state produced by the actual copies. At Late
    it reads that state after applying the scanned Early definitions. -/
theorem materialized_use_observes_definition (start : Position) (b : BlockShape)
    (aligned : b.MatchesExit scan start) (i : Nat) (bound : i ≤ b.body.length)
    (even : start % 2 = 0)
    (agree : s.Agrees frame expected before (Run.availableBefore (start + 2 * (i + 1))))
    {range : LiveRange T} (hr : range ∈ scan.liveRanges)
    {u : Occurrence T range.allocationType} (hu : u ∈ range.occurrences) (use : u.kind = .use) :
    let p := start + 2 * (i + 1)
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    let placed := pub.placeBlock h start b
    ∃ copies, (materialize placed).atPosition (b.instructionPosition i) = some copies ∧
      let transferred := execute before (ofCopies scratch copies)
      ∀ physical, (u.position = p ∧ physical = transferred) ∨
        (u.position = p + 1 ∧ s.DefinitionsApplied frame p expected transferred physical) →
      ∃ d, range.occurrences.head? = some d ∧
        ∃ loc : PhysicalLocation T, loc.1 = range.allocationType ∧
          pub.occurrences.lookup u.anchor = some loc ∧
          physical (.program loc.2.storage) = expected range.allocationType d.anchor := by
  intro p pub h placed
  obtain ⟨copies, found, earlyAgree⟩ :=
    materialized_instruction_agreement target laws wf packed valid done start b aligned i bound agree
  refine ⟨copies, found, ?_⟩
  intro transferred physical timing
  apply use_observes_definition wf packed valid.1 done hr hu use
  rcases timing with ⟨pos, rfl⟩ | ⟨pos, defs⟩
  · rw [pos]
    exact earlyAgree
  · rw [pos]
    have parity : p % 2 = 0 := by simp [p, Nat.add_mod, even]
    exact late_agreement target laws packed valid parity earlyAgree defs

variable {predecessor successor : T.AllocationType → OccurrenceAnchor → V}

/-- The parallel exit phase prepares the argument uses. The selected edge
    supplies the successor parameters from that intermediate state. -/
theorem exit_edge_preserves_agreement {e : BlockEdgeId} {exit entry : Position}
    (complete : scan.EntryComplete e exit entry)
    (passing : scan.EdgeValuesAgree e predecessor successor)
    (agree : s.Agrees frame predecessor before (Run.availableBefore exit)) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    s.Agrees frame successor
      (execute before (ofSchedule (pub.splitSequence h exit ++ pub.edgeSequence h e)))
      (Run.availableBefore (entry + 1)) := by
  intro pub h
  have afterExit := split_preserves_agreement target laws wf packed valid.1 valid.2.2 done agree
  rw [ofSchedule, List.map_append, execute, List.foldl_append]
  exact successor_entry_agreement target laws wf packed valid done complete passing afterExit

/-- Refinement applies to the entire arm. Sequential copies need only
    establish agreement at entry, even when the two phases cancel. -/
theorem materialized_successor_entry_agreement (start : Position) (b : BlockShape)
    (aligned : b.MatchesExit scan start) (arm : Arm) {edge : Edge BlockEdgeId}
    (selected : b.terminator.atArm arm = some edge) {entry : Position}
    (complete : scan.EntryComplete edge.moves (b.exitPosition start) entry)
    (passing : scan.EdgeValuesAgree edge.moves predecessor successor)
    (agree : s.Agrees frame predecessor before (Run.availableBefore (b.exitPosition start))) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    let placed := pub.placeBlock h start b
    ∃ copies, (materialize placed).atPosition (.edge arm) = some copies ∧
      s.Agrees frame successor (execute before (ofCopies scratch copies))
        (Run.availableBefore (entry + 1)) := by
  intro pub h placed
  have hit : (schedule placed).atPosition (.edge arm) =
      some (pub.splitSequence h (b.exitPosition start) ++ pub.edgeSequence h edge.moves) := by
    rw [Publication.placeBlock_at]
    simp only [selected, Option.map_some]
  have sound := CloverJIT.materialize_sound target.scratchSafe target.refl placed
    (placeBlock_validSchedule target laws wf packed valid done start b aligned)
  obtain ⟨copies, found, refines⟩ := copies_at sound hit
  exact ⟨copies, found, Agrees.of_refines refines
    (exit_edge_preserves_agreement target laws wf packed valid done complete passing agree)⟩

end Assignment
end CloverJIT.Allocation
