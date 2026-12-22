import CloverJIT.Cycle
import CloverJIT.TransferExamples
import CloverJIT.Verification

namespace CloverJIT.CycleExamples

open TransferExamples

-- Exercise a two-way cycle through reader lookup, the save, the first
-- write and the final write from the redirected source.
private def swapCopies (p : ParallelTransfer target) : Option (Copies target) := do
  let [a, b] := initializePending (compose [p]) | none
  guard (!a.ready && !b.ready)
  let src ← findReader [b] a.dst.storage
  let result := breakCycle a [b] src
  let [last] := result.remaining | none
  guard last.ready
  return result.copies ++ last.emit

private def widths : ParallelTransfer target :=
  ⟨[⟨.gpr64, .reg ⟨1⟩, .reg ⟨2⟩⟩,
    ⟨.gpr32, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

-- Save w1 before overwriting x1. The last move reads the narrow save.
private def widthCopies : Copies target :=
  [.mov (ty := .gpr32) .saved (.program ⟨1⟩),
   .mov (ty := .gpr64) (.program ⟨1⟩) (.program ⟨2⟩),
   .mov (ty := .gpr32) (.program ⟨2⟩) .saved]

example : swapCopies widths = some widthCopies := rfl
example : verifyRefinement (ofSchedule [widths]) (ofCopies scratch widthCopies) = true := rfl

-- In a longer cycle, skip the unrelated x3 read to find w1.
example : findReader (T := target)
    [⟨.gpr64, .reg ⟨2⟩, .program (.reg ⟨3⟩), false⟩,
     ⟨.gpr32, .reg ⟨3⟩, .program (.reg ⟨1⟩), false⟩] (.reg .gpr 1) =
    some ⟨.gpr32, .reg ⟨1⟩⟩ := rfl

private def slots : ParallelTransfer target :=
  ⟨[⟨.gpr64, .stack ⟨0⟩, .stack ⟨8⟩⟩,
    ⟨.simd64, .stack ⟨8⟩, .stack ⟨0⟩⟩], by decide⟩

-- The SIMD save survives the GPR stack copy through the temporary.
private def slotCopies : Copies target :=
  [.loadStack (ty := .simd64) .saved ⟨0⟩,
   .loadStack (ty := .gpr64) .temporary ⟨8⟩,
   .storeStack (ty := .gpr64) ⟨0⟩ .temporary,
   .storeStack (ty := .simd64) ⟨8⟩ .saved]

example : swapCopies slots = some slotCopies := rfl
example : verifyRefinement (ofSchedule [slots]) (ofCopies scratch slotCopies) = true := rfl

-- Deliberately violate scratch separation. The temporary destroys the saved origin.
private def overlapping : Scratch target :=
  { scratch with temporary := fun _ => scratch.saved .simd64 }

example : verifyRefinement (ofSchedule [slots]) (ofCopies overlapping slotCopies) = false := rfl

end CloverJIT.CycleExamples
