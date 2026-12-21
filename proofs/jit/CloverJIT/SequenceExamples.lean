import CloverJIT.SequenceProofs

namespace CloverJIT.SequenceExamples

-- A hypothetical lowering of the empty schedule reads an unrelated frame slot.
private def deadLoad : List (InsertedCopy .gpr) :=
  [.loadStack (.inr .saved) ⟨9999⟩]

-- The load writes only scratch, so every observable destination keeps its origin.
example : scheduledEffect [] = copyEffect deadLoad := by
  funext dst
  cases dst <;>
    simp [scheduledEffect, scheduledOrigin, copyEffect, deadLoad, copyPhase,
      origin, lookup, ProgramLocation.embed]

-- The location obligation detects the extra read even though its value is dead.
example : ¬ ∀ loc : ProgramLocation .gpr,
    UsesLocation deadLoad loc.embed → MentionsLocation [] loc := by
  intro allowed
  have used : UsesLocation deadLoad (ProgramLocation.embed (.stack ⟨9999⟩)) := by
    simp [UsesLocation, deadLoad, copyPhase, ProgramLocation.embed]
  have mentioned := allowed _ used
  simp [MentionsLocation] at mentioned

end CloverJIT.SequenceExamples
