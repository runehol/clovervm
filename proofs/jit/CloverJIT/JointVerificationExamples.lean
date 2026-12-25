import CloverJIT.JointVerification
import CloverJIT.TransferExamples

namespace CloverJIT.JointVerificationExamples

open TransferExamples

private def x (i : Fin 8) : RegisterAccess target .gpr64Raw := .program ⟨i⟩

-- Evaluate all three checks even after a bad read, so each rejection can
-- be isolated. The executable checker itself stops at the first failure.
private def checks (s : Sequence target) (cs : Copies target) : Option (Bool × Bool × Bool) := do
  let input ← SparseState.summarize (ofSchedule s)
  let out := ofCopies scratch cs
  return ((checkReads (requiredInputs input) out).isSome,
          input.origins.agreesOnProgram (Origins.execute out),
          programWriteCount out == input.origins.entries.length)

-- The first load is overwritten. Two surviving destinations need only x2.
private def fanOut : Sequence target :=
  [⟨[⟨.gpr64Raw, .reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩,
   ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩], by decide⟩,
   ⟨[⟨.gpr64Raw, .reg ⟨3⟩, .reg ⟨1⟩⟩], by decide⟩]

private def moves : Copies target := [.mov (x 1) (x 2), .mov (x 3) (x 2)]

example : verifyJoint scratch fanOut moves = true := rfl
example : verifyJoint scratch fanOut moves.reverse = true := rfl

-- Ordinary refinement permits this read. The origin supplies no final value.
private def deadRead : Copies target := .loadStack (ty := .gpr64Raw) .saved ⟨0⟩ :: moves
example : verifyRefinement (ofSchedule fanOut) (ofCopies scratch deadRead) = true := rfl
example : checks fanOut deadRead = some (false, true, true) := rfl
example : verifyJoint scratch fanOut deadRead = false := rfl

-- The count is right but x3 is missing and x4 was written instead.
private def misplaced : Copies target := [.mov (x 1) (x 2), .mov (x 4) (x 2)]
example : checks fanOut misplaced = some (true, false, true) := rfl
example : verifyJoint scratch fanOut misplaced = false := rfl

private def duplicate : Copies target := .mov (x 1) (x 2) :: moves
example : verifyRefinement (ofSchedule fanOut) (ofCopies scratch duplicate) = true := rfl
example : checks fanOut duplicate = some (true, true, false) := rfl
example : verifyJoint scratch fanOut duplicate = false := rfl
example : verifyJoint scratch fanOut (.mov (x 2) (x 2) :: moves) = false := rfl

-- Minimum incoming requirements allow either load reuse or two loads.
private def loads : Sequence target :=
  [⟨[⟨.gpr64Raw, .reg ⟨1⟩, .stack ⟨0⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .stack ⟨0⟩⟩], by decide⟩]

example : verifyJoint scratch loads [.loadStack (x 1) ⟨0⟩, .mov (x 2) (x 1)] = true := rfl
example : verifyJoint scratch loads [.loadStack (x 1) ⟨0⟩, .loadStack (x 2) ⟨0⟩] = true := rfl
example : verifyJoint scratch loads
    [.loadStack (x 1) ⟨0⟩, .mov (x 2) (x 1), .storeStack ⟨0⟩ (x 1)] = false := rfl

-- A register cannot be read at a new width without an intervening definition.
private def inconsistent : Sequence target :=
  [⟨[⟨.gpr32Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩], by decide⟩,
   ⟨[⟨.gpr64Raw, .reg ⟨3⟩, .reg ⟨1⟩⟩], by decide⟩]
example : checks inconsistent [] = none := rfl
example : verifyJoint scratch inconsistent [] = false := rfl

private def swap : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

example : verifyJoint scratch [swap, swap] [] = true := rfl
example : verifyJoint scratch [swap, swap] [.mov .saved (x 1)] = false := rfl
private def serialized : Copies target := [.mov (x 1) (x 2), .mov (x 2) (x 1)]
example : checks [swap] serialized = some (true, false, true) := rfl
example : verifyJoint scratch [swap] serialized = false := rfl

-- Same register numbers and origins, but the candidate reads x2 as w2.
private def narrow : Copies target :=
  [.mov (ty := .gpr32Raw) (.program ⟨1⟩) (.program ⟨2⟩), .mov (x 3) (x 2)]
example : checks fanOut narrow = some (false, true, true) := rfl
example : verifyJoint scratch fanOut narrow = false := rfl

-- Both scratch writes affect subsequent reads, but only the two stores count.
private def cells : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .stack ⟨0⟩, .stack ⟨8⟩⟩, ⟨.simd64, .stack ⟨8⟩, .stack ⟨0⟩⟩], by decide⟩

private def swapCells : Copies target :=
  [.loadStack (ty := .simd64) .saved ⟨0⟩,
   .loadStack (ty := .gpr64Raw) .temporary ⟨8⟩,
   .storeStack (ty := .gpr64Raw) ⟨0⟩ .temporary,
   .storeStack (ty := .simd64) ⟨8⟩ .saved]

example : programWriteCount (ofCopies scratch swapCells) = 2 := rfl
example : verifyJoint scratch [cells] swapCells = true := rfl

end CloverJIT.JointVerificationExamples
