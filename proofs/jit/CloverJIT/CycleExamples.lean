import CloverJIT.ResolverProofs
import CloverJIT.CompositionProofs
import CloverJIT.TransferExamples
import CloverJIT.Verification

namespace CloverJIT.CycleExamples

open TransferExamples

-- Exercise a two-way cycle through reader lookup, the save, the first
-- write and the final write from the redirected source.
private def swapCopies (p : ParallelTransfer target) : Option (Copies target) := do
  let ps := initializePending (compose [p])
  if h : ps = [] then none
  else
    let result := step ps h
    let [last] := result.remaining | none
    guard last.ready
    return result.copies ++ last.emit

private def widths : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩,
    ⟨.gpr32Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

-- Save w1 before overwriting x1. The last move reads the narrow save.
private def widthCopies : Copies target :=
  [.mov (ty := .gpr32Raw) .saved (.program ⟨1⟩),
   .mov (ty := .gpr64Raw) (.program ⟨1⟩) (.program ⟨2⟩),
   .mov (ty := .gpr32Raw) (.program ⟨2⟩) .saved]

example : swapCopies widths = some widthCopies := rfl
example : verifyRefinement (ofSchedule [widths]) (ofCopies scratch widthCopies) = true := rfl

-- In a longer cycle, skip the unrelated x3 read to find w1.
example : findReader (T := target)
    [⟨.gpr64Raw, .reg ⟨2⟩, .program (.reg ⟨3⟩), false⟩,
     ⟨.gpr32Raw, .reg ⟨3⟩, .program (.reg ⟨1⟩), false⟩] (.reg .gpr 1) =
    some ⟨.gpr32Raw, .reg ⟨1⟩⟩ := rfl

private def slots : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .stack ⟨0⟩, .stack ⟨8⟩⟩,
    ⟨.simd64, .stack ⟨8⟩, .stack ⟨0⟩⟩], by decide⟩

-- The SIMD save survives the GPR stack copy through the temporary.
private def slotCopies : Copies target :=
  [.loadStack (ty := .simd64) .saved ⟨0⟩,
   .loadStack (ty := .gpr64Raw) .temporary ⟨8⟩,
   .storeStack (ty := .gpr64Raw) ⟨0⟩ .temporary,
   .storeStack (ty := .simd64) ⟨8⟩ .saved]

example : swapCopies slots = some slotCopies := rfl
example : verifyRefinement (ofSchedule [slots]) (ofCopies scratch slotCopies) = true := rfl

private def stackCycle := initializePending (compose [slots])
private theorem nonempty : stackCycle ≠ [] := by intro h; cases h
private theorem valid : ValidPending scratch stackCycle :=
  initializePending_valid scratch _
    (compose_refines [slots] ((inferTypes_isSome_iff _).mp rfl)).consistent

-- After the GPR stack copy, the remaining SIMD store still sees the old A.
example :
    let r := step stackCycle nonempty
    r.remaining.map (fun c =>
      (c.ty, c.dst.storage, origin (ofCopies scratch r.copies) (c.src.storage scratch))) =
      [(.simd64, .stack 8 8, .program (.stack 0 8))] :=
  Resolver.step_survivor_origins scratch_safe interferes_refl nonempty valid

-- The second step consumes the live save left by the first.
example : Refines [ofPending scratch stackCycle valid.unique]
    (ofCopies scratch slotCopies ++ [ofPending scratch [] (by simp)]) := by
  have first := step_refines scratch_safe interferes_refl nonempty valid
  have next := step_preserves_valid scratch_safe interferes_refl nonempty valid
  have more : (step stackCycle nonempty).remaining ≠ [] := by intro h; cases h
  exact first.continue (step_refines scratch_safe interferes_refl more next)

-- Deliberately violate scratch separation. The temporary destroys the saved origin.
private def overlapping : Scratch target :=
  { scratch with temporary := fun _ => scratch.saved .simd64 }

example : verifyRefinement (ofSchedule [slots]) (ofCopies overlapping slotCopies) = false := rfl

end CloverJIT.CycleExamples
