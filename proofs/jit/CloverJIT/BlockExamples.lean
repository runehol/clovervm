import CloverJIT.BlockProofs

namespace CloverJIT.BlockExamples

private def gpr (phases : TransferSequence .gpr) : Sequence
  | .gpr => phases
  | .simd => []

private def reload : ParallelTransfer .gpr :=
  ⟨[⟨.reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩

private def move : ParallelTransfer .gpr :=
  ⟨[⟨.reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

private def store : ParallelTransfer .gpr :=
  ⟨[⟨.stack ⟨1⟩, .reg ⟨2⟩⟩], by decide⟩

private def phases (b : AllocatedBlock) (pos : Position) :=
  ((schedule b).atPosition pos).map fun s => s .gpr

private def copies (b : AllocatedBlock) (pos : Position) (cls : RegisterClass) :=
  ((materialize b).atPosition pos).map fun ops => ops cls

private def lone : AllocatedBlock where
  entry := gpr [reload, reload]
  body := []
  beforeTerminator := gpr [move, store]
  terminator := .terminal ⟨7⟩

-- Exact coverage keeps repeated phases even if composition removes a write.
example : phases lone (.body 0) = none := rfl
example : phases lone .beforeTerminator = some [reload, reload, move, store] := rfl
example : phases lone (.edge .unconditional) = none := rfl

private def branch : AllocatedBlock where
  entry := gpr [reload]
  body := [⟨⟨7⟩, gpr [move]⟩, ⟨⟨8⟩, gpr [store]⟩]
  beforeTerminator := gpr []
  terminator := .conditionalBranch ⟨9⟩ (gpr [reload, move])
    ⟨⟨3⟩, gpr [store, reload]⟩ ⟨⟨3⟩, gpr []⟩

example : phases branch (.body 0) = some [reload, move] := rfl
example : phases branch (.body 1) = some [store] := rfl
example : phases branch (.body 2) = none := rfl
example : phases branch .beforeTerminator = some [] := rfl
example : phases branch (.edge .trueEdge) = some [reload, move, store, reload] := rfl
example : phases branch (.edge .falseEdge) = some [reload, move] := rfl
example : phases branch (.edge .unconditional) = none := rfl

-- Even if instruction 7 is an original move, the store starts a new trace.
example : copies branch (.body 1) .gpr = some [.storeStack ⟨1⟩ (.inl ⟨2⟩)] := by decide +kernel
example : (materialize branch).body.map Instruction.id = [⟨7⟩, ⟨8⟩] := rfl
example : (materialize branch).terminator.map (fun _ e => e.target) =
    .conditionalBranch ⟨9⟩ ⟨3⟩ ⟨3⟩ := rfl

-- Both arms read the exit reload. Only the true arm stores the result.
example : copies branch (.edge .trueEdge) .gpr =
    some [.loadStack (.inl ⟨1⟩) ⟨0⟩, .mov (.inl ⟨2⟩) (.inl ⟨1⟩),
          .storeStack ⟨1⟩ (.inl ⟨1⟩)] := by decide +kernel
example : copies branch (.edge .falseEdge) .gpr =
    some [.loadStack (.inl ⟨1⟩) ⟨0⟩, .mov (.inl ⟨2⟩) (.inl ⟨1⟩)] := by decide +kernel

private def mixed : Sequence
  | .gpr => [move]
  | .simd => [⟨[⟨.reg ⟨0⟩, .stack ⟨2⟩⟩], by decide⟩]

private def jump : AllocatedBlock :=
  { lone with terminator := .unconditionalBranch ⟨10⟩ (gpr [reload]) ⟨⟨4⟩, mixed⟩ }

example : copies jump (.edge .unconditional) .gpr =
    some [.loadStack (.inl ⟨1⟩) ⟨0⟩, .mov (.inl ⟨2⟩) (.inl ⟨1⟩)] := by decide +kernel
example : copies jump (.edge .unconditional) .simd =
    some [.loadStack (.inl ⟨0⟩) ⟨2⟩] := by decide +kernel

-- Slot 0 occurs in the body and on both edges, but never before the terminator.
private def misplaced : Copies
  | .gpr => [.loadStack (.inr .saved) ⟨0⟩]
  | .simd => []

example : ¬ UsesOnlyScheduledLocations (schedule branch)
    { materialize branch with beforeTerminator := misplaced } := by
  intro valid
  obtain ⟨s, hs, allowed⟩ := valid .beforeTerminator misplaced rfl
  change some (gpr []) = some s at hs
  cases hs
  have used : UsesLocation (misplaced .gpr) (ProgramLocation.embed (.stack ⟨0⟩)) := by
    simp [UsesLocation, misplaced, copyPhase, ProgramLocation.embed]
  have mentioned := allowed .gpr _ used
  simp [MentionsLocation, gpr] at mentioned

end CloverJIT.BlockExamples
