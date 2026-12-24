import CloverJIT.Allocation.ValidSequences
import CloverJIT.BlockProofs

namespace CloverJIT.Allocation

/-- Original graph order and identities. Each arm carries its own edge ID
    even when both arms target the same block. -/
structure BlockShape where
  body : List InstructionId
  terminator : Terminator (Edge BlockEdgeId)

namespace BlockShape

/-- Entry, body, terminator and exit each use an Early/Late pair. -/
def width (b : BlockShape) : Nat := 2 * (b.body.length + 3)

def exitPosition (b : BlockShape) (start : Position) : Position :=
  start + 2 * (b.body.length + 2)

/-- Exclusive end of live range coverage. Only a branch can consume
    edge arguments at the Early position of the exit pair. -/
def stop (b : BlockShape) (start : Position) : Position :=
  match b.terminator with
  | .terminal _ => b.exitPosition start
  | _ => b.exitPosition start + 1

/-- The scanner and publication must agree on the exit of each supplied
    binding. Arms without arguments require no witness. -/
def MatchesExit {T : Target} (b : BlockShape) (scan : LiveRangeScan T) (start : Position) : Prop :=
  ∀ arm edge, b.terminator.atArm arm = some edge →
    ∀ binding ∈ scan.edgeBindings, binding.edge = edge.moves →
      binding.exitPosition = b.exitPosition start

end BlockShape

variable {T : Target}

namespace Publication

variable (pub : Publication T) (h : pub.UniqueDestinations)

/-- Parameters have already been supplied. The first attachment goes
    before the first instruction, which may itself be the terminator. -/
def placeBlock (start : Position) (b : BlockShape) : AllocatedBlock T :=
  let before := fun i => pub.splitSequence h (start + 2 * (i + 1))
  let exit := pub.splitSequence h (b.exitPosition start)
  let attach := fun (e : Edge BlockEdgeId) => Edge.mk e.target (pub.edgeSequence h e.moves)
  { entry := []
    body := b.body.zipIdx.map fun (id, i) => ⟨id, before i⟩
    beforeTerminator := before b.body.length
    terminator := match b.terminator with
      | .terminal id => .terminal id
      | .unconditionalBranch id e => .unconditionalBranch id exit (attach e)
      | .conditionalBranch id t f => .conditionalBranch id exit (attach t) (attach f) }

/-- Repeat the scanner traversal without storing block positions. -/
def placeBlocks (blocks : List BlockShape) (start : Position := 0) : List (AllocatedBlock T) :=
  go blocks start []
where
  go : List BlockShape → Position → List (AllocatedBlock T) → List (AllocatedBlock T)
    | [], _, acc => acc.reverse
    | b :: rest, p, acc => go rest (p + b.width) (pub.placeBlock h p b :: acc)

private theorem go_eq (blocks : List BlockShape) (start : Position)
    (acc : List (AllocatedBlock T)) :
    placeBlocks.go pub h blocks start acc = acc.reverse ++ pub.placeBlocks h blocks start := by
  induction blocks generalizing start acc with
  | nil => simp [placeBlocks, placeBlocks.go]
  | cons b rest ih =>
    unfold placeBlocks
    rw [placeBlocks.go, placeBlocks.go, ih, ih (start + b.width) [_]]
    simp

theorem placeBlocks_at (blocks : List BlockShape) (i : Nat) (start : Position := 0) :
    (pub.placeBlocks h blocks start)[i]? = blocks[i]?.map fun b =>
      pub.placeBlock h (start + ((blocks.take i).map BlockShape.width).sum) b := by
  induction blocks generalizing i start with
  | nil => simp [placeBlocks, placeBlocks.go]
  | cons b rest ih =>
    rw [placeBlocks, placeBlocks.go, go_eq]
    cases i <;> simp [ih, Nat.add_assoc]

theorem placeBlock_originals (start : Position) (b : BlockShape) :
    let placed := pub.placeBlock h start b
    placed.body.map Instruction.id = b.body ∧
      placed.terminator.targets = b.terminator.map (fun _ e => e.target) := by
  constructor
  · apply List.ext_getElem?; intro i
    simp [placeBlock, Function.comp_def]
  · cases b with
    | mk body term => cases term <;> rfl

/-- Exact placement, including absent arms and out-of-bounds body indices. -/
theorem placeBlock_at (start : Position) (b : BlockShape) (pos : CloverJIT.Position) :
    (schedule (pub.placeBlock h start b)).atPosition pos =
      match pos with
      | .body i => b.body[i]?.map fun _ => pub.splitSequence h (start + 2 * (i + 1))
      | .beforeTerminator => some (pub.splitSequence h (start + 2 * (b.body.length + 1)))
      | .edge arm => (b.terminator.atArm arm).map fun edge =>
          pub.splitSequence h (b.exitPosition start) ++ pub.edgeSequence h edge.moves := by
  rw [schedule_coverage]
  cases pos with
  | body i => simp [AllocatedBlock.phasesAt, placeBlock, Function.comp_def]
  | beforeTerminator => simp [AllocatedBlock.phasesAt, placeBlock]
  | edge arm =>
    cases b with
    | mk body term => cases term <;> cases arm <;> rfl

end Publication

namespace Assignment

variable {bs : Array (Bundle T)} {a : AllocationTarget T}
    {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T} {scratch : Scratch T}
    (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
    (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (valid : s.Valid a) (done : s.Complete)

theorem placeBlock_validSchedule (start : Position) (b : BlockShape)
    (matchesExit : b.MatchesExit scan start) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    ValidSchedule a.interferes (pub.placeBlock h start b) := by
  intro pub h pos phases hit
  rw [Publication.placeBlock_at] at hit
  cases pos with
  | body i =>
    obtain ⟨_, _, rfl⟩ := Option.map_eq_some_iff.mp hit
    exact split_validSequence target laws wf packed valid done _
  | beforeTerminator =>
    cases hit
    exact split_validSequence target laws wf packed valid done _
  | edge arm =>
    obtain ⟨edge, present, rfl⟩ := Option.map_eq_some_iff.mp hit
    exact exit_edge_validSequence target laws wf packed valid done _ _ (matchesExit arm edge present)

/-- Publication visits blocks in scanner order. The sum of prior widths
    describes their numbering without adding any fields to the scan. -/
theorem placeBlocks_validSchedule (blocks : List BlockShape)
    (aligned : ∀ (i : Nat) (b : BlockShape), blocks[i]? = some b →
      b.MatchesExit scan ((blocks.take i).map BlockShape.width).sum) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    ∀ placed ∈ pub.placeBlocks h blocks, ValidSchedule a.interferes placed := by
  intro pub h placed mem
  obtain ⟨i, hit⟩ := List.mem_iff_getElem?.mp mem
  rw [Publication.placeBlocks_at, Nat.zero_add] at hit
  obtain ⟨b, present, rfl⟩ := Option.map_eq_some_iff.mp hit
  exact placeBlock_validSchedule target laws wf packed valid done _ b (aligned i b present)

end Assignment
end CloverJIT.Allocation
