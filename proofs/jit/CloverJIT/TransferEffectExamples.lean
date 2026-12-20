import CloverJIT.TransferEffect

namespace CloverJIT.TransferEffectExamples

private def x1 : ProgramLocation .gpr := .reg ⟨1⟩
private def x2 : ProgramLocation .gpr := .reg ⟨2⟩
private def x3 : ProgramLocation .gpr := .reg ⟨3⟩

example : scheduledEffect [] x1 = x1.embed := by decide
example : copyEffect [] x1 = x1.embed := by decide

-- The same two assignments give different answers across a phase boundary.
private def first : ParallelTransfer .gpr := ⟨[⟨x2, x1⟩], by decide⟩
private def second : ParallelTransfer .gpr := ⟨[⟨x3, x2⟩], by decide⟩
private def together : ParallelTransfer .gpr := ⟨[⟨x2, x1⟩, ⟨x3, x2⟩], by decide⟩

example : scheduledOrigin [together] x3 = x2 := by decide
example : scheduledOrigin [first, second] x3 = x1 := by decide

private def swap : ParallelTransfer .gpr := ⟨[⟨x1, x2⟩, ⟨x2, x1⟩], by decide⟩
private def r1 : AnyRegister .gpr := .inl ⟨1⟩
private def r2 : AnyRegister .gpr := .inl ⟨2⟩
private def saved : AnyRegister .gpr := .inr .saved
private def swapCopies : List (InsertedCopy .gpr) :=
  [.mov saved r1, .mov r1 r2, .mov r2 saved]

example : scheduledEffect [swap] x1 = x2.embed := by decide
example : scheduledEffect [swap] x2 = x1.embed := by decide
example : copyEffect swapCopies x1 = scheduledEffect [swap] x1 := by decide
example : copyEffect swapCopies x2 = scheduledEffect [swap] x2 := by decide
example : copyEffect swapCopies x3 = x3.embed := by decide

-- Dropping the save makes x2 depend on the incoming scratch contents.
example : copyEffect swapCopies.tail x2 = .reg saved := by decide
example : copyEffect swapCopies.tail x2 ≠ scheduledEffect [swap] x2 := by decide

-- Here the second move overwrites the scratch read before it can escape.
example : copyEffect [.mov r1 saved, .mov r1 r2] x1 = x2.embed := by decide

private def stackCopy : ParallelTransfer .simd :=
  ⟨[⟨.stack ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩
private def throughTemporary : List (InsertedCopy .simd) :=
  [.loadStack (.inr .temporary) ⟨0⟩, .storeStack ⟨1⟩ (.inr .temporary)]

example : copyEffect throughTemporary (.stack ⟨1⟩) = .stack ⟨0⟩ := by decide
example : copyEffect throughTemporary (.stack ⟨1⟩) =
    scheduledEffect [stackCopy] (.stack ⟨1⟩) := by decide

end CloverJIT.TransferEffectExamples
