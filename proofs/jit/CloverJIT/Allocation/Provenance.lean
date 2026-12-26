import CloverJIT.Allocation.DefinitionWrites
import CloverJIT.Allocation.EdgeValues
import CloverJIT.Allocation.SplitAgreement

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T}
  {scratch : Scratch T}

abbrev Provenance (T : Target) := AnyStorage T → Option OccurrenceAnchor

namespace Publication

/-- Sweep numerical positions using only the scan and published assignments
    and transfers. Block parameters are definitions. Check edges separately.
    Storage retains its last write even when the value is no longer live. -/
def stateBefore (pub : Publication T) (scan : LiveRangeScan T)
    (h : pub.UniqueDestinations) {V : Type} (expected : T.AllocationType → OccurrenceAnchor → V)
    (initial : AnyStorage T → V) : Position → AnyStorage T → V
  | 0 => initial
  | p + 1 =>
    let before := pub.stateBefore scan h expected initial p
    let reads := execute before (ofSchedule (pub.splitSequence h p))
    applyDefinitions expected (pub.definitionWrites scan p) reads

def provenanceBefore (pub : Publication T) (scan : LiveRangeScan T)
    (h : pub.UniqueDestinations) : Position → Provenance T :=
  pub.stateBefore scan h (fun _ k => some k) (fun _ => none)

/-- Uses observe the state after simultaneous transfers and before definitions. -/
def provenanceAfter (pub : Publication T) (scan : LiveRangeScan T)
    (h : pub.UniqueDestinations) (p : Position) : Provenance T :=
  execute (pub.provenanceBefore scan h p) (ofSchedule (pub.splitSequence h p))

/-- A property of the scan and the published output alone. -/
def UsesObserveDefinitions (pub : Publication T) (scan : LiveRangeScan T)
    (h : pub.UniqueDestinations) : Prop :=
  ∀ range ∈ scan.liveRanges, ∀ u ∈ range.occurrences, u.kind = .use →
    ∃ d, range.occurrences.head? = some d ∧
      ∃ loc : PhysicalLocation T, loc.1 = range.allocationType ∧
        pub.occurrences.lookup u.anchor = some loc ∧
        pub.provenanceAfter scan h u.position (.program loc.2.storage) = some d.anchor

/-- Start each arm from the same state after the common exit transfers.
    Observe the incoming anchors before parameters introduce local names. -/
def edgeProvenance (pub : Publication T) (scan : LiveRangeScan T)
    (h : pub.UniqueDestinations) (b : EdgeBinding) : Provenance T :=
  execute (pub.provenanceAfter scan h b.exitPosition) (ofSchedule (pub.edgeSequence h b.edge))

/-- Each supplied binding delivers the definition supplying its argument,
    even when the parameter already occupies the argument's storage. -/
def EdgesObserveDefinitions (pub : Publication T) (scan : LiveRangeScan T)
    (h : pub.UniqueDestinations) : Prop :=
  ∀ b ∈ scan.edgeBindings, ∃ r ∈ scan.liveRanges, ∃ u ∈ r.occurrences,
    u.anchor = b.argument ∧ u.position = b.exitPosition ∧ u.kind = .use ∧
    ∃ d, r.occurrences.head? = some d ∧ ∃ dst : PhysicalLocation T,
      dst.1 = r.allocationType ∧ pub.occurrences.lookup b.parameter = some dst ∧
      pub.edgeProvenance scan h b (.program dst.2.storage) = some d.anchor

end Publication

namespace Assignment

/-- No run is available before position zero, so the initial state is arbitrary. -/
theorem state_before_agrees (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned) (free : s.ConflictFree a)
    (done : s.Complete) {V : Type} (expected : T.AllocationType → OccurrenceAnchor → V)
    (initial : AnyStorage T → V) (p : Position) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    s.Agrees frame expected (pub.stateBefore scan h expected initial p)
      (Run.availableBefore p) := by
  intro pub h
  induction p with
  | zero =>
    intro i x out mem l assigned r hr available
    exact absurd available.1 (Nat.not_lt_zero _)
  | succ p ih =>
    have reads := split_preserves_agreement target laws wf packed part free done ih
    have unique := originKeys_nodup part free packed.valid target laws
    rw [Publication.stateBefore]
    exact definitions_preserve_agreement part free packed.valid target laws reads
      (published_definitionsApplied wf packed part done unique p expected _)

theorem provenance_after_agrees (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    (p : Position) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    s.Agrees frame (fun _ k => some k) (pub.provenanceAfter scan h p)
      (Run.availableAfter p) :=
  split_preserves_agreement target laws wf packed valid.1 valid.2.2 done
    (state_before_agrees target laws wf packed valid.1 valid.2.2 done
      (fun _ k => some k) (fun _ => none) p)

theorem published_uses_observe_definitions (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    pub.UsesObserveDefinitions scan h := by
  intro pub h range hr u hu use
  exact use_observes_definition wf packed valid.1 done hr hu use
    (provenance_after_agrees target laws wf packed valid done u.position)

theorem published_edges_observe_definitions (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    pub.EdgesObserveDefinitions scan h := by
  intro pub h b hb
  exact edge_binding_value target laws wf packed valid.1 valid.2.2 done hb
    (provenance_after_agrees target laws wf packed valid done b.exitPosition)

end Assignment
end CloverJIT.Allocation
