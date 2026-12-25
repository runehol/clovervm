import CloverJIT.BlockProofs
import CloverJIT.TransferExamples

namespace CloverJIT.BlockExamples

open TransferExamples

private def reload : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩

private def move : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

private def store : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .stack ⟨8⟩, .reg ⟨2⟩⟩], by decide⟩

private def phases (b : AllocatedBlock target) (pos : Position) :=
  (schedule b).atPosition pos

private def lone : AllocatedBlock target where
  entry := [reload, reload]
  body := []
  beforeTerminator := [move, store]
  terminator := .terminal ⟨7⟩

-- Exact coverage keeps repeated phases even if composition removes a write.
example : phases lone (.body 0) = none := rfl
example : phases lone .beforeTerminator = some [reload, reload, move, store] := rfl
example : phases lone (.edge .unconditional) = none := rfl

private def branch : AllocatedBlock target where
  entry := [reload]
  body := [⟨⟨7⟩, [move]⟩, ⟨⟨8⟩, [store]⟩]
  beforeTerminator := []
  terminator := .conditionalBranch ⟨9⟩ [reload, move]
    ⟨⟨3⟩, [store, reload]⟩ ⟨⟨3⟩, []⟩

example : phases branch (.body 0) = some [reload, move] := rfl
example : phases branch (.body 1) = some [store] := rfl
example : phases branch (.body 2) = none := rfl
example : phases branch .beforeTerminator = some [] := rfl
example : phases branch (.edge .trueEdge) = some [reload, move, store, reload] := rfl
example : phases branch (.edge .falseEdge) = some [reload, move] := rfl
example : phases branch (.edge .unconditional) = none := rfl

example : (materialize branch).body.map Instruction.id = [⟨7⟩, ⟨8⟩] := rfl
example : (materialize branch).terminator.map (fun _ e => e.target) =
    .conditionalBranch ⟨9⟩ ⟨3⟩ ⟨3⟩ := rfl

private def simdLoad : ParallelTransfer target :=
  ⟨[⟨.simd64, .reg ⟨0⟩, .stack ⟨8⟩⟩], by decide⟩

private def jump : AllocatedBlock target :=
  { lone with terminator := .unconditionalBranch ⟨10⟩ [reload] ⟨⟨4⟩, [move, simdLoad]⟩ }

example : phases jump (.edge .unconditional) = some [reload, move, simdLoad] := rfl

-- Compare typed source and destination storage in emission order.
private def emits (b : AllocatedBlock target) (pos : Position) (expected : Copies target) :=
  let keys := fun cs => (ofCopies scratch cs).flatMap fun p =>
    p.assignments.map fun a => (a.ty, a.dst, a.src)
  ((materialize b).atPosition pos).map keys == some (keys expected)

private def x (i : Fin 8) : RegisterAccess target .gpr64Raw := .program ⟨i⟩

example : emits branch (.body 1) [.storeStack ⟨8⟩ (x 2)] := by decide +kernel
example : emits branch (.edge .trueEdge)
    [.loadStack (x 1) ⟨0⟩, .mov (x 2) (x 1), .storeStack ⟨8⟩ (x 1)] := by decide +kernel
example : emits branch (.edge .falseEdge)
    [.loadStack (x 1) ⟨0⟩, .mov (x 2) (x 1)] := by decide +kernel
example : emits jump (.edge .unconditional)
    [.loadStack (x 1) ⟨0⟩, .mov (x 2) (x 1),
     .loadStack (ty := .simd64) (.program ⟨0⟩) ⟨8⟩] := by decide +kernel

-- Each attachment is valid alone. A SIMD read cannot consume a GPR store.
private theorem validStore : ValidSequence interferes [store] := by
  refine ⟨(inferTypes_isSome_iff _).mp rfl, ?_⟩
  intro a b ha hb
  simp [Mentions, MentionsStorage, ofSchedule, ofPhase, store, ProgramLocation.storage] at ha hb
  rcases ha with rfl | rfl <;> rcases hb with rfl | rfl <;> simp [interferes]

private theorem validLoad : ValidSequence interferes [simdLoad] := by
  refine ⟨(inferTypes_isSome_iff _).mp rfl, ?_⟩
  intro a b ha hb
  simp [Mentions, MentionsStorage, ofSchedule, ofPhase, simdLoad, ProgramLocation.storage] at ha hb
  rcases ha with rfl | rfl <;> rcases hb with rfl | rfl <;> simp [interferes]

private def conflict : AllocatedBlock target where
  entry := []
  body := []
  beforeTerminator := []
  terminator := .conditionalBranch ⟨9⟩ [store] ⟨⟨3⟩, []⟩ ⟨⟨3⟩, [simdLoad]⟩

example : ¬ ValidSchedule interferes conflict := by
  intro h
  exact (inferTypes_none_iff _).mp rfl (h (.edge .falseEdge) [store, simdLoad] rfl).1

example : ¬ ValidSchedule interferes
    { branch with entry := [store], body := [⟨⟨7⟩, [simdLoad]⟩] } := by
  intro h
  exact (inferTypes_none_iff _).mp rfl (h (.body 0) [store, simdLoad] rfl).1

-- The same attachments are independent across an original instruction and
-- across mutually exclusive arms, even when the arms share a target.
private def independent : AllocatedBlock target where
  entry := [store]
  body := [⟨⟨7⟩, []⟩]
  beforeTerminator := [simdLoad]
  terminator := .conditionalBranch ⟨9⟩ [] ⟨⟨3⟩, [store]⟩ ⟨⟨3⟩, [simdLoad]⟩

private theorem validIndependent : ValidSchedule interferes independent := by
  rw [validSchedule_iff]
  intro pos s present
  cases pos with
  | body i =>
    cases i with
    | zero => cases present; exact validStore
    | succ i => simp [AllocatedBlock.phasesAt, independent] at present
  | beforeTerminator => cases present; exact validLoad
  | edge arm =>
    cases arm with
    | unconditional => cases present
    | trueEdge => cases present; exact validStore
    | falseEdge => cases present; exact validLoad

-- A narrower read of a subrange has a different storage key. Inference
-- succeeds, but complete-position storage compatibility rejects the overlap.
private def narrow : ParallelTransfer target :=
  ⟨[⟨.gpr32Raw, .reg ⟨1⟩, .stack ⟨12⟩⟩], by decide⟩

example : TypeConsistent [store, narrow] := (inferTypes_isSome_iff _).mp rfl

example : ¬ ValidSchedule interferes
    { lone with entry := [store], beforeTerminator := [narrow] } := by
  intro h
  have compat := (h .beforeTerminator [store, narrow] rfl).2
  have eq := compat (.stack 8 8) (.stack 12 4)
    ⟨_, .head _, _, .head _, Or.inr rfl⟩
    ⟨_, .tail _ (.head _), _, .head _, Or.inl rfl⟩
    (by simp [interferes])
  contradiction

-- Slot 0 occurs elsewhere in the block, but never before the terminator.
private def misplaced : Copies target := [.loadStack (ty := .gpr64Raw) .saved ⟨0⟩]

example : ¬ Block.Refines (Block.map ofSchedule (schedule branch))
    (Block.map (ofCopies scratch) { materialize branch with beforeTerminator := misplaced }) := by
  intro h
  have used : Mentions (ofCopies scratch misplaced) (.stack 0 8) :=
    ⟨_, .head _, _, .head _, Or.inl rfl⟩
  have localOnly := Option.rel_some_some.mp (h.locations .beforeTerminator)
  have mentioned : Mentions (ofSchedule (T := target) []) (.stack 0 8) := localOnly _ used
  simp [Mentions, MentionsStorage, ofSchedule] at mentioned

private def terminalOnly : AllocatedBlock target :=
  { lone with entry := [store], beforeTerminator := [] }

private theorem validTerminal : ValidSchedule interferes terminalOnly := by
  rw [validSchedule_iff]
  intro pos s present
  cases pos with
  | body i => cases present
  | beforeTerminator => cases present; exact validStore
  | edge arm => cases arm <;> cases present

example : PreservesTypingAtPositions (Block.map ofSchedule (schedule terminalOnly))
    (Block.map (ofCopies scratch) (materialize terminalOnly)) :=
  (materialize_sound scratch_safe interferes_refl terminalOnly validTerminal).types

example : Block.map scheduledEffect (schedule independent) =
    Block.map (copyEffect scratch) (materialize independent) :=
  materialize_effects scratch_safe interferes_refl independent validIndependent

-- Erasure cannot detect a swap between edges to the same target.
private def swapped : MaterializedBlock target :=
  { materialize independent with
    terminator :=
      .conditionalBranch ⟨9⟩ ⟨⟨3⟩, lowerSequence [simdLoad]⟩ ⟨⟨3⟩, lowerSequence [store]⟩ }

example : Block.map (fun _ => ()) (schedule independent) = Block.map (fun _ => ()) swapped := rfl

example : ¬ Block.Refines (Block.map ofSchedule (schedule independent))
    (Block.map (ofCopies scratch) swapped) := by
  intro h
  have edge := Option.rel_some_some.mp (h.2 (.edge .trueEdge))
  have eq := congrFun edge.1 (.stack 8 8)
  exact absurd eq (by decide +kernel)

end CloverJIT.BlockExamples
