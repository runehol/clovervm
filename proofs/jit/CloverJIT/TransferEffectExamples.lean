import CloverJIT.TransferEffect
import CloverJIT.TransferExamples

namespace CloverJIT.TransferEffectExamples

open TransferExamples

private def x1 : ProgramLocation target .gpr64Raw := .reg ⟨1⟩
private def x2 : ProgramLocation target .gpr64Raw := .reg ⟨2⟩
private def x3 : ProgramLocation target .gpr64Raw := .reg ⟨3⟩
private def r1 : RegisterAccess target .gpr64Raw := .program ⟨1⟩
private def r2 : RegisterAccess target .gpr64Raw := .program ⟨2⟩

example : scheduledEffect (T := target) [] x1.storage = .program x1.storage := by decide
example : copyEffect scratch [] x1.storage = .program x1.storage := by decide

-- A later phase reads the previous phase's result.
private def first : ParallelTransfer target := ⟨[⟨.gpr64Raw, x2, x1⟩], by decide⟩
private def second : ParallelTransfer target := ⟨[⟨.gpr64Raw, x3, x2⟩], by decide⟩
private def together : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, x2, x1⟩, ⟨.gpr64Raw, x3, x2⟩], by decide⟩

example : scheduledEffect [together] x3.storage = .program x2.storage := by decide
example : scheduledEffect [first, second] x3.storage = .program x1.storage := by decide

-- The second read sees the original x1 only when the writes are simultaneous.
private def swap : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, x1, x2⟩, ⟨.gpr64Raw, x2, x1⟩], by decide⟩
private def serialized : Copies target := [.mov r1 r2, .mov r2 r1]
private def throughSave : Copies target := [.mov .saved r1, .mov r1 r2, .mov r2 .saved]

example : scheduledEffect [swap] x1.storage = .program x2.storage := by decide
example : scheduledEffect [swap] x2.storage = .program x1.storage := by decide
example : copyEffect scratch serialized x2.storage = .program x2.storage := by decide
example : copyEffect scratch throughSave x1.storage = scheduledEffect [swap] x1.storage := by decide
example : copyEffect scratch throughSave x2.storage = scheduledEffect [swap] x2.storage := by decide

-- Execution also agrees for arbitrary values, without deciding equality on them.
example {V : Type} (before : AnyStorage target → V) :
    execute before (ofSchedule [swap]) (.program x2.storage) =
      before (.program x1.storage) := by
  rw [execute_eq_origin]
  rfl

example {V : Type} (before : AnyStorage target → V) :
    execute before (ofCopies scratch throughSave) (.program x3.storage) =
      before (.program x3.storage) := by
  rw [execute_eq_origin]
  rfl

-- A missing save leaves a scratch origin. An overwritten read is invisible to provenance.
example : copyEffect scratch throughSave.tail x2.storage = .scratch (scratch.saved .gpr64Raw) := by decide
example : copyEffect scratch [.mov r1 .saved, .mov r1 r2] x1.storage =
    .program x2.storage := by decide

private def d1 : ProgramLocation target .simd64 := .reg ⟨1⟩
private def slot : ProgramLocation target .gpr64Raw := .stack ⟨0⟩
private def replaceSlot : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, slot, x1⟩, ⟨.simd64, d1, .stack ⟨0⟩⟩], by decide⟩
private def loadFirst : Copies target :=
  [.loadStack (ty := .simd64) (.program ⟨1⟩) ⟨0⟩, .storeStack ⟨0⟩ r1]

-- The load must precede the store even though they use different allocation types.
example : scheduledEffect [replaceSlot] d1.storage = .program slot.storage := by decide
example : copyEffect scratch loadFirst d1.storage = scheduledEffect [replaceSlot] d1.storage := by decide
example : copyEffect scratch loadFirst slot.storage = .program x1.storage := by decide
example : copyEffect scratch loadFirst.reverse d1.storage = .program x1.storage := by decide

private def stackCopy : ParallelTransfer target :=
  ⟨[⟨.simd64, .stack ⟨8⟩, .stack ⟨0⟩⟩], by decide⟩
private def throughTemporary : Copies target :=
  [.loadStack (ty := .simd64) .temporary ⟨0⟩, .storeStack (ty := .simd64) ⟨8⟩ .temporary]

example : copyEffect scratch throughTemporary (.stack 8 8) =
    scheduledEffect [stackCopy] (.stack 8 8) := by decide

end CloverJIT.TransferEffectExamples
