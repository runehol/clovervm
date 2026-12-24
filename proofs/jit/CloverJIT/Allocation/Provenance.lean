import CloverJIT.Allocation.DefinitionWrites
import CloverJIT.Allocation.EdgeValues
import CloverJIT.Allocation.SplitAgreement

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T}
  {scratch : Scratch T}

abbrev Provenance (T : Target) := AnyStorage T → Option OccurrenceAnchor

namespace Publication

/-- Sweep numerical positions starting with empty storage. Block parameters
    introduce their own anchors. Edge bindings are checked separately. -/
def provenanceBefore (pub : Publication T) (scan : LiveRangeScan T)
    (h : pub.UniqueDestinations) : Position → Provenance T
  | 0 => fun _ => none
  | p + 1 =>
    let reads := execute (pub.provenanceBefore scan h p) (ofSchedule (pub.splitSequence h p))
    applyDefinitions (fun _ k => some k) (pub.definitionWrites scan p) reads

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

theorem provenance_before_agrees (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    (p : Position) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    s.Agrees frame (fun _ k => some k) (pub.provenanceBefore scan h p)
      (Run.availableBefore p) := by
  intro pub h
  induction p with
  | zero =>
    intro i x out mem l assigned r hr available
    exact absurd available.1 (Nat.not_lt_zero _)
  | succ p ih =>
    have reads := split_preserves_agreement target laws wf packed valid.1 valid.2.2 done ih
    have unique := originKeys_nodup valid.1 valid.2.2 packed.valid target laws
    rw [Publication.provenanceBefore]
    exact definitions_preserve_agreement valid.1 valid.2.2 packed.valid target laws reads
      (published_definitionsApplied wf packed valid.1 done unique p (fun _ k => some k) _)

theorem provenance_after_agrees (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    (p : Position) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    s.Agrees frame (fun _ k => some k) (pub.provenanceAfter scan h p)
      (Run.availableAfter p) :=
  split_preserves_agreement target laws wf packed valid.1 valid.2.2 done
    (provenance_before_agrees target laws wf packed valid done p)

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
