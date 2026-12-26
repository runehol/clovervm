import CloverJIT.Inference
import CloverJIT.TransferExamples

namespace CloverJIT.InferenceExamples

open TransferExamples

example : inferTypes (T := target) [] = some (fun _ => none) := rfl

-- The first assignment overwrites x1, but the parallel read still needs the
-- old w1. The following phase reads the new x1, repeating the demand on x2.
private def retype : Sequence target :=
  [⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr32Raw, .reg ⟨3⟩, .reg ⟨1⟩⟩], by decide⟩,
   ⟨[⟨.gpr64Raw, .reg ⟨4⟩, .reg ⟨1⟩⟩], by decide⟩]

example : inferTypes (ofSchedule retype) = some (fun loc =>
    if loc = .program (.reg .gpr 1) then some .gpr32Raw
    else if loc = .program (.reg .gpr 2) then some .gpr64Raw else none) := rfl

example : (summarize (ofSchedule retype)).map (fun s => s.origins (.program (.reg .gpr 4))) =
    some (.program (.reg .gpr 2)) := rfl

-- A wide read after a narrow move traces back to register 2 at the wrong width.
private def wrongWidth := ofCopies scratch
  [.mov (ty := .gpr32Raw) (.program ⟨1⟩) (.program ⟨2⟩),
   .mov (ty := .gpr64Raw) (.program ⟨3⟩) (.program ⟨1⟩)]

example : inferTypes wrongWidth = none := rfl
example : ¬ TypeConsistentTrace wrongWidth := (inferTypes_none_iff _).mp rfl

-- Both writes are discarded, but their incompatible reads still conflict.
private def discarded := ofCopies scratch
  [.mov (ty := .gpr32Raw) .temporary (.program ⟨1⟩),
   .mov (ty := .gpr64Raw) .temporary (.program ⟨1⟩)]

example : inferTypes discarded = none := rfl

-- Reads within one phase also have to agree on a single incoming type.
private def conflicting : Sequence target :=
  [⟨[⟨.gpr32Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨3⟩, .reg ⟨2⟩⟩], by decide⟩]

example : inferTypes (ofSchedule conflicting) = none := rfl

-- A suffix may require an incoming save. Supplying the save moves the
-- requirement to its program source.
private def restore := ofCopies scratch [.mov (ty := .gpr64Raw) (.program ⟨1⟩) .saved]
private def save := ofCopies scratch [.mov (ty := .gpr64Raw) .saved (.program ⟨2⟩)]

example : inferTypes restore =
    some (fun loc => if loc = .scratch (scratch.saved .gpr64Raw) then some .gpr64Raw else none) := rfl

example : inferTypes (save ++ restore) =
    some (fun loc => if loc = .program (.reg .gpr 2) then some .gpr64Raw else none) := rfl

-- Even a self-copy demands an incoming value.
example : inferTypes (ofCopies scratch [.mov (ty := .gpr64Raw) (.program ⟨1⟩) (.program ⟨1⟩)]) =
    some (fun loc => if loc = .program (.reg .gpr 1) then some .gpr64Raw else none) := rfl

-- The old stack occupant is SIMD. The new GPR occupant comes from x2.
private def replaceSlot : Sequence target :=
  [⟨[⟨.gpr64Raw, .stack ⟨0⟩, .reg ⟨2⟩⟩, ⟨.simd64, .reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩,
   ⟨[⟨.gpr64Raw, .reg ⟨3⟩, .stack ⟨0⟩⟩], by decide⟩]

example : inferTypes (ofSchedule replaceSlot) = some (fun loc =>
    if loc = .program (.stack 0 8) then some .simd64
    else if loc = .program (.reg .gpr 2) then some .gpr64Raw else none) := rfl

end CloverJIT.InferenceExamples
