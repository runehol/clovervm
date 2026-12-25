import CloverJIT.Verification
import CloverJIT.TransferExamples

namespace CloverJIT.VerificationExamples

open TransferExamples

private def x1 : RegisterAccess target .gpr64Raw := .program ⟨1⟩
private def x2 : RegisterAccess target .gpr64Raw := .program ⟨2⟩
private def x3 : RegisterAccess target .gpr64Raw := .program ⟨3⟩

private def swap : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

private def sequential := ofCopies scratch [.mov .saved x1, .mov x1 x2, .mov x2 .saved]

example : verifyRefinement (ofSchedule [swap]) sequential = true := rfl
example : verifyRefinement sequential (ofSchedule [swap]) = true := rfl
example : verifyRefinement (ofSchedule [swap]) sequential.tail = false := rfl

-- A missing or extra destination fails even with identical incoming demands.
private def single := ofCopies scratch [.mov x1 x2]
private def fanOut := ofCopies scratch [.mov x1 x2, .mov x3 x2]

example : verifyRefinement single fanOut = false := rfl
example : verifyRefinement fanOut single = false := rfl

-- Dropping a demand is legal. Reintroducing it is not.
private def overwritten := ofCopies scratch [.mov x1 x3, .mov x1 x2]

example : verifyRefinement overwritten single = true := rfl
example : verifyRefinement single overwritten = false := rfl

-- The overwritten scratch read is checked even though its value cannot escape.
private def uninitialized := ofCopies scratch [.mov x1 .saved, .mov x1 x2]

example : verifyRefinement single uninitialized = false := rfl
example : verifyRefinement single (ofCopies scratch [.mov .saved x2, .mov x1 .saved]) = true := rfl

-- Equal storage effects do not authorize a change of width.
private def narrow := ofCopies scratch [.mov (ty := .gpr32Raw) (.program ⟨1⟩) (.program ⟨2⟩)]

example : verifyRefinement single narrow = false := rfl
example : verifyRefinement narrow single = false := rfl

-- An inconsistent input cannot refine even itself.
private def invalid := narrow ++ ofCopies scratch [.mov x3 x1]

example : verifyRefinement invalid invalid = false := rfl

-- The first assignment changes the slot's type. A parallel load still reads
-- the incoming SIMD value, whereas a load after the store would read a GPR.
private def replaceSlot : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .stack ⟨0⟩, .reg ⟨2⟩⟩, ⟨.simd64, .reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩

private def loadFirst := ofCopies scratch
  [.loadStack (ty := .simd64) (.program ⟨1⟩) ⟨0⟩, .storeStack ⟨0⟩ x2]

example : verifyRefinement (ofSchedule [replaceSlot]) loadFirst = true := rfl
example : verifyRefinement loadFirst (ofSchedule [replaceSlot]) = true := rfl
example : verifyRefinement (ofSchedule [replaceSlot]) loadFirst.reverse = false := rfl

-- Ordinary refinement imposes no minimum write count.
example : verifyRefinement single (single ++ single) = true := rfl

end CloverJIT.VerificationExamples
