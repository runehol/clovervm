import CloverJIT.Composition

namespace CloverJIT.CompositionExamples

private def x1 : ProgramLocation .gpr := .reg ⟨1⟩
private def x2 : ProgramLocation .gpr := .reg ⟨2⟩
private def x3 : ProgramLocation .gpr := .reg ⟨3⟩
private def x4 : ProgramLocation .gpr := .reg ⟨4⟩
private def slot : ProgramLocation .gpr := .stack ⟨0⟩

-- Compare every location in the fixtures, including untouched inputs.
private def effects (phases : TransferSequence .gpr) :=
  [x1, x2, x3, x4, slot].map (scheduledEffect phases)

private def identities : ParallelTransfer .gpr :=
  ⟨[⟨x1, x1⟩, ⟨slot, slot⟩], by decide⟩

example : (compose (cls := .gpr) []).val.assignments = [] := by decide
example : effects [(compose []).val] = effects [] := by decide
example : (compose [identities]).val.assignments = [] := by decide
example : effects [(compose [identities]).val] = effects [identities] := by decide

private def swap : ParallelTransfer .gpr :=
  ⟨[⟨x1, x2⟩, ⟨x2, x1⟩], by decide⟩

example : (compose [swap, swap]).val.assignments = [] := by decide
example : effects [(compose [swap, swap]).val] = effects [swap, swap] := by decide

-- Restoring x1 cancels its write. Both remaining destinations read the initial x1.
private def fanOut : TransferSequence .gpr :=
  [swap, ⟨[⟨x3, x2⟩, ⟨x1, x2⟩], by decide⟩]

example : (compose fanOut).val.assignments = [⟨x2, x1⟩, ⟨x3, x1⟩] := by decide
example : effects [(compose fanOut).val] = effects fanOut := by decide

-- Even though x1 is restored in phase two, its first write precedes x2's.
private def reinsert : TransferSequence .gpr :=
  [swap, ⟨[⟨x1, x2⟩], by decide⟩, ⟨[⟨x2, x4⟩, ⟨x1, x3⟩], by decide⟩]

example : (compose reinsert).val.assignments = [⟨x1, x3⟩, ⟨x2, x4⟩] := by decide
example : effects [(compose reinsert).val] = effects reinsert := by decide

-- The fixed operand reads the spilled value, never the incoming stack contents.
private def spillThenFixed : TransferSequence .gpr :=
  [⟨[⟨slot, x2⟩], by decide⟩, ⟨[⟨x1, slot⟩], by decide⟩]

example : (compose spillThenFixed).val.assignments = [⟨slot, x2⟩, ⟨x1, x2⟩] := by decide
example : effects [(compose spillThenFixed).val] = effects spillThenFixed := by decide

end CloverJIT.CompositionExamples
