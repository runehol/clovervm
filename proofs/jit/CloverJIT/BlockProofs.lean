import CloverJIT.Block
import CloverJIT.SequenceProofs

namespace CloverJIT

variable {T U V : Type}

/-- The placement table, read directly from the allocated attachments for one
    class. This specification never calls schedule or the transfer interpreter. -/
def AllocatedBlock.phasesAt (b : AllocatedBlock) (cls : RegisterClass) :
    Position → Option (TransferSequence cls)
  | .body i => b.body[i]?.map fun inst =>
    (if i = 0 then b.entry cls else []) ++ inst.before cls
  | .beforeTerminator =>
    some ((if b.body.isEmpty then b.entry cls else []) ++ b.beforeTerminator cls)
  | .edge arm =>
    match b.terminator, arm with
    | .unconditionalBranch _ exit e, .unconditional => some (exit cls ++ e.moves cls)
    | .conditionalBranch _ exit t _, .trueEdge => some (exit cls ++ t.moves cls)
    | .conditionalBranch _ exit _ e, .falseEdge => some (exit cls ++ e.moves cls)
    | _, _ => none

/-- Exact ordered coverage, including repeated phases and absent positions. -/
theorem schedule_coverage (b : AllocatedBlock) (pos : Position) (cls : RegisterClass) :
    ((schedule b).atPosition pos).map (fun s => s cls) = b.phasesAt cls pos := by
  rcases b with ⟨entry, body, before, term⟩
  cases pos with
  | body i =>
    cases body <;> cases i <;>
      simp [schedule, Block.atPosition, AllocatedBlock.phasesAt, appendSequences,
        Function.comp_def]
  | beforeTerminator => cases body <;> rfl
  | edge arm => cases body <;> cases term <;> cases arm <;> rfl

theorem Terminator.atArm_map (f : Arm → T → U) (term : Terminator T) (arm : Arm) :
    (term.map f).atArm arm = (term.atArm arm).map (f arm) := by
  cases term <;> cases arm <;> rfl

theorem Block.atPosition_map (f : T → U) (b : TransferBlock T) (pos : Position) :
    (Block.map f b).atPosition pos = (b.atPosition pos).map f := by
  cases pos with
  | body i => simp [Block.map, Block.atPosition, Function.comp_def]
  | beforeTerminator => rfl
  | edge arm => simp [Block.map, Block.atPosition, Terminator.atArm_map, Function.comp_def]

theorem Block.map_comp (f : T → U) (g : U → V) (b : TransferBlock T) :
    Block.map g (Block.map f b) = Block.map (g ∘ f) b := by
  rcases b with ⟨_, _, term⟩
  cases term <;> simp [Block.map, List.map_map, Function.comp_def, Terminator.map]

theorem describe_lower : describeCopies ∘ lower = describeSequence := by
  funext s cls
  exact (lowerSequence_correct (s cls)).symm

/-- Each program endpoint must occur at this very position and in this class. -/
def UsesOnlyScheduledLocations (scheduled : ScheduledBlock) (out : MaterializedBlock) : Prop :=
  ∀ pos copies, out.atPosition pos = some copies →
    ∃ s, scheduled.atPosition pos = some s ∧
      ∀ cls (loc : ProgramLocation cls), UsesLocation (copies cls) loc.embed →
        MentionsLocation (s cls) loc

theorem materialize_sound (b : AllocatedBlock) :
    let scheduled := schedule b
    let out := materialize b
    Block.map describeSequence scheduled = Block.map describeCopies out ∧
      UsesOnlyScheduledLocations scheduled out := by
  constructor
  · rw [materialize, Block.map_comp, describe_lower]
  · intro pos copies h
    rw [materialize, Block.atPosition_map] at h
    obtain ⟨s, hs, rfl⟩ := Option.map_eq_some_iff.mp h
    exact ⟨s, hs, fun cls loc => lowerSequence_locations (s cls) loc⟩

/-- Preserve the body in order, including repeated IDs. -/
theorem materialize_preserves_originals (b : AllocatedBlock) :
    (materialize b).body.map Instruction.id = b.body.map Instruction.id := by
  have ids := congrArg (fun d : DescribedBlock => d.body.map Instruction.id)
    (materialize_sound b).1
  simp only [Block.map, List.map_map, Function.comp_def] at ids
  refine ids.symm.trans ?_
  rcases b with ⟨_, body, _, _⟩
  cases body <;> rfl

def AllocatedTerminator.targets : AllocatedTerminator → Terminator BlockId
  | .unconditionalBranch id _ e => .unconditionalBranch id e.target
  | .conditionalBranch id _ t e => .conditionalBranch id t.target e.target
  | .terminal id => .terminal id

theorem materialize_preserves_terminator (b : AllocatedBlock) :
    (materialize b).terminator.map (fun _ e => e.target) = b.terminator.targets := by
  rcases b with ⟨_, body, _, term⟩
  cases body <;> cases term <;> rfl

end CloverJIT
