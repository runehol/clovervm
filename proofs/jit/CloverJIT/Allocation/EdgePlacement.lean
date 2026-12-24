import CloverJIT.Allocation.BlockPlacement

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {blocks : List BlockShape}

/-- Identify an arm by its source block index and branch direction. -/
def BlockShape.HasArm (blocks : List BlockShape) (e : BlockEdgeId) (i : Nat) (arm : Arm) : Prop :=
  ∃ b edge, blocks[i]? = some b ∧ b.terminator.atArm arm = some edge ∧ edge.moves = e

def BlockShape.UniqueEdgeIds (blocks : List BlockShape) : Prop :=
  ∀ ⦃e i arm j other⦄, HasArm blocks e i arm → HasArm blocks e j other → i = j ∧ arm = other

/-- Several bindings may refer to the same arm, including repeated arguments. -/
def LiveRangeScan.EdgesPresent (scan : LiveRangeScan T) (blocks : List BlockShape) : Prop :=
  ∀ binding ∈ scan.edgeBindings, ∃ i arm, BlockShape.HasArm blocks binding.edge i arm

def Publication.EdgeAttached (pub : Publication T) (h : pub.UniqueDestinations)
    (blocks : List BlockShape) (binding : EdgeBinding) : Prop :=
  ∃ i : Nat, ∃ arm placed, BlockShape.HasArm blocks binding.edge i arm ∧
    (∀ j other, BlockShape.HasArm blocks binding.edge j other → i = j ∧ arm = other) ∧
    (pub.placeBlocks h blocks)[i]? = some placed ∧
    (schedule placed).atPosition (.edge arm) =
      some (pub.splitSequence h binding.exitPosition ++ pub.edgeSequence h binding.edge)

/-- This also locates bindings whose transfers were identities. -/
theorem Publication.edge_attachment (pub : Publication T) (h : pub.UniqueDestinations)
    (unique : BlockShape.UniqueEdgeIds blocks) (present : scan.EdgesPresent blocks)
    (aligned : ∀ (i : Nat) (b : BlockShape), blocks[i]? = some b →
      b.MatchesExit scan ((blocks.take i).map BlockShape.width).sum)
    {binding : EdgeBinding} (hb : binding ∈ scan.edgeBindings) :
    pub.EdgeAttached h blocks binding := by
  obtain ⟨i, arm, hit⟩ := present binding hb
  have only := fun j other => @unique binding.edge i arm j other hit
  obtain ⟨b, edge, found, atArm, id⟩ := hit
  refine ⟨i, arm, pub.placeBlock h ((blocks.take i).map BlockShape.width).sum b,
    ⟨b, edge, found, atArm, id⟩, only, ?_, ?_⟩
  · rw [placeBlocks_at, found, Nat.zero_add]
    rfl
  · rw [placeBlock_at, aligned i b found arm edge atArm binding hb id.symm]
    simp [atArm, id]

/-- Every published edge row occurs as a complete parallel phase after
    the common exit sequence on its unique outgoing arm. -/
theorem Assignment.published_edge_placed (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    (unique : BlockShape.UniqueEdgeIds blocks) (present : scan.EdgesPresent blocks)
    (aligned : ∀ (i : Nat) (b : BlockShape), blocks[i]? = some b →
      b.MatchesExit scan ((blocks.take i).map BlockShape.width).sum) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    ∀ e moves, (e, moves) ∈ pub.edges →
      ∃ binding ∈ scan.edgeBindings, binding.edge = e ∧ pub.EdgeAttached h blocks binding ∧
        (pub.edgeSequence h e).map ParallelTransfer.assignments = [moves] := by
  intro pub h e moves row
  let pairs := scan.connections.filterMap (Publication.edgeMove (s.occurrenceAssignments frame))
  change (e, moves) ∈ Publication.group pairs at row
  obtain ⟨q, hq, eq⟩ := List.mem_map.mp row
  cases eq
  have hit := List.mem_eraseDups.mp hq
  suffices ∃ b ∈ scan.edgeBindings, b.edge = e from by
    obtain ⟨b, hb, id⟩ := this
    refine ⟨b, hb, id, pub.edge_attachment h unique present aligned hb, ?_⟩
    rw [Publication.edgeSequence_exact]
    change ((Publication.group pairs).lookup e).toList = _
    rw [Publication.group_lookup, ite_eq_left hit]
    rfl
  obtain ⟨⟨key, m⟩, hm, rfl⟩ := List.mem_map.mp hit
  obtain ⟨c, hc, move⟩ := List.mem_filterMap.mp hm
  cases c with
  | sameAsInput => contradiction
  | blockEdge id arg param =>
    have ok := wf.2.2.1 _ hc
    obtain ⟨_, _, _, _, _, copy⟩ := Publication.edgeMove_binding done valid.1 packed ok frame
    rw [copy, Publication.move] at move
    split at move
    · contradiction
    cases move
    obtain ⟨p, q, _, left, right⟩ := Connection.edge_endpoints ok
    exact ⟨⟨key, .edgeArgument key arg, .result param, p, q⟩, List.mem_filterMap.mpr ⟨_, hc, by simp [left, right]⟩, rfl⟩

end CloverJIT.Allocation
