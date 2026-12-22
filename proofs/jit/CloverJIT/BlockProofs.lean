import CloverJIT.Block
import CloverJIT.InferenceProofs

namespace CloverJIT

variable {T : Target}

/-- The placement table, read directly from the allocated attachments without
    calling schedule or the transfer interpreter. -/
def AllocatedBlock.phasesAt (b : AllocatedBlock T) :
    Position → Option (Sequence T)
  | .body i => b.body[i]?.map fun inst =>
    (if i = 0 then b.entry else []) ++ inst.before
  | .beforeTerminator =>
    some ((if b.body.isEmpty then b.entry else []) ++ b.beforeTerminator)
  | .edge arm =>
    match b.terminator, arm with
    | .unconditionalBranch _ exit e, .unconditional => some (exit ++ e.moves)
    | .conditionalBranch _ exit t _, .trueEdge => some (exit ++ t.moves)
    | .conditionalBranch _ exit _ e, .falseEdge => some (exit ++ e.moves)
    | _, _ => none

/-- Exact ordered coverage, including repeated phases and absent positions. -/
theorem schedule_coverage (b : AllocatedBlock T) (pos : Position) :
    (schedule b).atPosition pos = b.phasesAt pos := by
  rcases b with ⟨entry, body, before, term⟩
  cases pos with
  | body i =>
    cases body <;> cases i <;>
      simp [schedule, Block.atPosition, AllocatedBlock.phasesAt]
  | beforeTerminator => cases body <;> rfl
  | edge arm => cases body <;> cases term <;> cases arm <;> rfl

/-- Check the complete sequence at each position, separately for each arm. -/
def ValidSchedule (interferes : Interference T) (b : AllocatedBlock T) : Prop :=
  ∀ pos phases, (schedule b).atPosition pos = some phases → ValidSequence interferes phases

theorem validSchedule_iff (interferes : Interference T) (b : AllocatedBlock T) :
    ValidSchedule interferes b ↔
      ∀ pos phases, b.phasesAt pos = some phases → ValidSequence interferes phases := by
  simp only [ValidSchedule, schedule_coverage]

variable {U V W : Type}

theorem Terminator.atArm_map (f : Arm → U → V) (term : Terminator U) (arm : Arm) :
    (term.map f).atArm arm = (term.atArm arm).map (f arm) := by
  cases term <;> cases arm <;> rfl

theorem Block.atPosition_map (f : U → V) (b : TransferBlock U) (pos : Position) :
    (Block.map f b).atPosition pos = (b.atPosition pos).map f := by
  cases pos with
  | body i => simp [Block.map, Block.atPosition, Function.comp_def]
  | beforeTerminator => rfl
  | edge arm => simp [Block.map, Block.atPosition, Terminator.atArm_map, Function.comp_def]

theorem Block.map_comp (f : U → V) (g : V → W) (b : TransferBlock U) :
    Block.map g (Block.map f b) = Block.map (g ∘ f) b := by
  rcases b with ⟨_, _, term⟩
  cases term <;> simp [Block.map, List.map_map, Function.comp_def, Terminator.map]

/-- Preserve the body in order, including repeated IDs. -/
theorem materialize_preserves_originals (b : AllocatedBlock T) :
    (materialize b).body.map Instruction.id = b.body.map Instruction.id := by
  simp only [materialize, Block.map, List.map_map, Function.comp_def]
  rcases b with ⟨_, body, _, _⟩
  cases body <;> rfl

def AllocatedTerminator.targets : AllocatedTerminator T → Terminator BlockId
  | .unconditionalBranch id _ e => .unconditionalBranch id e.target
  | .conditionalBranch id _ t e => .conditionalBranch id t.target e.target
  | .terminal id => .terminal id

theorem materialize_preserves_terminator (b : AllocatedBlock T) :
    (materialize b).terminator.map (fun _ e => e.target) = b.terminator.targets := by
  rcases b with ⟨_, body, _, term⟩
  cases body <;> cases term <;> rfl

end CloverJIT
