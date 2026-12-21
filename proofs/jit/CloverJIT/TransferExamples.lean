import CloverJIT.Transfer

namespace CloverJIT.TransferExamples

private def x1 : ProgramLocation .gpr := .reg ⟨1⟩
private def x2 : ProgramLocation .gpr := .reg ⟨2⟩
private def slot : ProgramLocation .gpr := .stack ⟨0⟩

example : x1.embed = .reg (.inl ⟨1⟩) := rfl
example : slot.embed = .stack ⟨0⟩ := rfl

private def swap : ParallelTransfer .gpr :=
  ⟨[⟨x1, x2⟩, ⟨x2, x1⟩], by decide⟩

-- The self-copy participates in the same fan-out as the two other reads.
private def fanOut : ParallelTransfer .gpr :=
  ⟨[⟨x1, x1⟩, ⟨x2, x1⟩, ⟨slot, x1⟩], by decide⟩

private def scheduled : Sequence
  | .gpr => [swap, ⟨[], by decide⟩, fanOut]
  | .simd => []

example : (scheduled .gpr).map (·.assignments.map Assignment.dst) =
    [[x1, x2], [], [x1, x2, slot]] := by decide
example : scheduled .simd = [] := rfl

-- Even identical writes and self-copies count towards destination uniqueness.
example {cls : RegisterClass} (dst a b : ProgramLocation cls) :
    ¬ ∃ phase : ParallelTransfer cls,
      phase.assignments = [⟨dst, a⟩, ⟨dst, b⟩] := by
  rintro ⟨phase, h⟩
  have unique := phase.unique
  simp [h] at unique

private def v0 : ProgramRegister .simd := ⟨0⟩
private def v1 : ProgramRegister .simd := ⟨1⟩

example : ParallelTransfer .simd :=
  ⟨[⟨.reg v0, .stack ⟨0⟩⟩, ⟨.stack ⟨1⟩, .reg v1⟩], by decide⟩

example : Copies
  | .gpr => [.mov (.inr .saved) (.inl ⟨1⟩), .mov (.inl ⟨1⟩) (.inl ⟨2⟩),
             .mov (.inl ⟨2⟩) (.inr .saved)]
  | .simd => [.loadStack (.inr .temporary) ⟨0⟩, .storeStack ⟨1⟩ (.inr .temporary)]

private def saved : ScratchRegister .gpr := .saved
private def gpr : AnyRegister .gpr := .inl ⟨1⟩
private def simd : AnyRegister .simd := .inl v0
private def stack : StackSlot .gpr := ⟨0⟩

/--
error: Application type mismatch: The argument
  saved
has type
  ScratchRegister RegisterClass.gpr
but is expected to have type
  ProgramRegister RegisterClass.gpr
in the application
  Location.reg saved
-/
#guard_msgs in
example : ProgramLocation .gpr := .reg saved

/--
error: Application type mismatch: The argument
  simd
has type
  AnyRegister RegisterClass.simd
but is expected to have type
  AnyRegister RegisterClass.gpr
in the application
  InsertedCopy.mov gpr simd
-/
#guard_msgs in
example : InsertedCopy .gpr := .mov gpr simd

/--
error: Application type mismatch: The last
  stack
argument has type
  StackSlot RegisterClass.gpr
but is expected to have type
  AnyRegister RegisterClass.gpr
in the application
  InsertedCopy.storeStack stack stack
-/
#guard_msgs in
example : InsertedCopy .gpr := .storeStack stack stack

end CloverJIT.TransferExamples
