import CloverJIT.SparseOrigins
import CloverJIT.TransferExamples

namespace CloverJIT.SparseOriginsExamples

open TransferExamples

private def x1 : AnyStorage target := .program (.reg .gpr 1)
private def x2 : AnyStorage target := .program (.reg .gpr 2)
private def x3 : AnyStorage target := .program (.reg .gpr 3)

example (loc : AnyStorage target) : (Origins.empty (T := target)).lookup loc = loc := rfl

private def initial : Origins target := .empty
private def overwritten := (initial.set x1 x2).set x1 x3

example : overwritten.entries = [(x1, x3)] := rfl
example : (overwritten.set x1 x1).entries = [] := rfl

-- Replacing one destination leaves the other reader of x2 intact.
private def fanOut := (initial.set x1 x2).set x3 x2

example : fanOut.entries.length = 2 := rfl
example : fanOut.lookup x1 = x2 := rfl
example : (fanOut.set x1 x1).lookup x3 = x2 := rfl

private def swap : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

-- Look up each source once in the pre-phase snapshot.
private def swapped := Origins.execute (ofSchedule [swap])

example : swapped.lookup x1 = x2 := rfl
example : swapped.lookup x2 = x1 := rfl

-- A second swap removes both entries without erasing either read demand.
private def cancelled := SparseState.summarize (ofSchedule [swap, swap])

example : cancelled.map (·.origins.entries) = some [] := rfl
example : cancelled.map (·.requirements) = some (fun loc =>
    if loc = x1 then some .gpr64Raw else if loc = x2 then some .gpr64Raw else none) := rfl

-- The stack destination and source share storage across allocation types.
private def replaceSlot : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .stack ⟨0⟩, .reg ⟨2⟩⟩, ⟨.simd64, .reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩

private def mixed := SparseState.summarize (ofSchedule [replaceSlot])

example : mixed.map (fun s => s.origins.lookup (.program (.reg .simd 1))) = some (.program (.stack 0 8)) := rfl
example : mixed.map (fun s => s.origins.lookup (.program (.stack 0 8))) = some x2 := rfl
example : mixed.map (fun s => s.requirements (.program (.stack 0 8))) = some (some .simd64) := rfl

-- A wide read through a narrow save conflicts at the original program register.
private def wrongWidth := ofCopies scratch
  [.mov (ty := .gpr32Raw) .saved (.program ⟨2⟩),
   .mov (ty := .gpr64Raw) (.program ⟨1⟩) .saved]

example : SparseState.summarize wrongWidth = none := rfl

end CloverJIT.SparseOriginsExamples
