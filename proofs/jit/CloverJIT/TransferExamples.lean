import CloverJIT.Transfer

namespace CloverJIT.TransferExamples

/-- Small AArch64 model with program registers 0–7 in each class. -/
inductive RegisterClass where
  | gpr | simd
  deriving DecidableEq

inductive AllocationType where
  | gpr32 | gpr64 | simd64 | simd128
  deriving DecidableEq

def AllocationType.registerClass : AllocationType → RegisterClass
  | .gpr32 | .gpr64 => .gpr
  | .simd64 | .simd128 => .simd

def AllocationType.width : AllocationType → Nat
  | .gpr32 => 4
  | .gpr64 | .simd64 => 8
  | .simd128 => 16

structure RegisterRef (ty : AllocationType) where
  index : Fin 8

structure StackRef (ty : AllocationType) where
  byteOffset : Int

inductive Storage where
  | reg (cls : RegisterClass) (index : Fin 8)
  | stack (start : Int) (size : Nat)
  deriving DecidableEq

abbrev target : Target where
  AllocationType := AllocationType
  ProgramStorage := Storage
  ScratchStorage := RegisterClass × Nat
  allocationTypeEq := inferInstance
  programStorageEq := inferInstance
  scratchStorageEq := inferInstance
  ProgramRegisterAccess := RegisterRef
  StackAccess := StackRef
  registerStorage := fun {ty} r => .reg ty.registerClass r.index
  stackStorage := fun {ty} s => .stack s.byteOffset ty.width

-- Compare physical register numbers even across the two logical categories.
def interferes : Interference target
  | .scratch r, .program (.reg cls i)
  | .program (.reg cls i), .scratch r => r = (cls, i.val)
  | .program (.stack a n), .program (.stack b m) =>
    a = b ∧ n = m ∨ (a < b + m ∧ b < a + n)
  | a, b => a = b

theorem interferes_refl (a : AnyStorage target) : interferes a a := by
  cases a with
  | scratch => rfl
  | program p => cases p <;> simp [interferes]

def scratch : Scratch target where
  saved t := (t.registerClass, if t.registerClass = .gpr then 16 else 30)
  temporary t := (t.registerClass, if t.registerClass = .gpr then 17 else 31)

theorem scratch_safe : ScratchSafe interferes scratch where
  savedProgram := by
    intro t p
    cases p <;> cases t <;> simp [scratch, interferes, AllocationType.registerClass] <;> omega
  temporaryProgram := by
    intro t p
    cases p <;> cases t <;> simp [scratch, interferes, AllocationType.registerClass] <;> omega
  savedTemporary := by
    intro t u
    cases t <;> cases u <;> simp [scratch, interferes, AllocationType.registerClass]
  savedCompatible := fun _ _ _ _ h => h
  temporaryCompatible := fun _ _ _ _ h => h

private def x1 : ProgramLocation target .gpr64 := .reg ⟨1⟩
private def w1 : ProgramLocation target .gpr32 := .reg ⟨1⟩
private def d1 : ProgramLocation target .simd64 := .reg ⟨1⟩
private def q1 : ProgramLocation target .simd128 := .reg ⟨1⟩

example : x1.storage = w1.storage := rfl
example : d1.storage = q1.storage := rfl
example : x1.storage ≠ d1.storage := by decide
example : (RegisterAccess.program (T := target) (ty := .gpr64) ⟨1⟩).storage scratch =
    AnyStorage.program (T := target) x1.storage := rfl

private def slot (ty : AllocationType) (offset : Int) : ProgramLocation target ty :=
  .stack ⟨offset⟩

example : (slot .gpr64 0).storage = (slot .simd64 0).storage := rfl

private def pairCompatible (a b : target.ProgramStorage) : Prop :=
  CompatibleStorage (T := target) interferes (fun p => p = a ∨ p = b)

example : ¬ pairCompatible (slot .gpr32 0).storage (slot .gpr64 0).storage := by
  intro h
  have same := h _ _ (.inl rfl) (.inr rfl) (by simp [slot, ProgramLocation.storage,
    target, interferes, AllocationType.width])
  exact (by decide : AnyStorage.program (T := target) (slot .gpr32 0).storage ≠
    AnyStorage.program (T := target) (slot .gpr64 0).storage) same

example : pairCompatible (slot .gpr64 0).storage (slot .simd64 8).storage := by
  rintro a b (rfl | rfl) (rfl | rfl) <;>
    simp [slot, ProgramLocation.storage, target, interferes, AllocationType.width]

example : (RegisterAccess.saved (T := target) (ty := .gpr32)).storage scratch =
    (RegisterAccess.saved (T := target) (ty := .gpr64)).storage scratch := rfl

private def badScratch : Scratch target :=
  { scratch with temporary := fun t => if t = .gpr32 then (.gpr, 16) else scratch.temporary t }

example : ¬ ScratchSafe interferes badScratch := by
  intro h
  exact h.savedTemporary .gpr64 .gpr32 rfl

-- Different constructors alone do not rule out a bad physical binding.
private def aliasesProgram : Scratch target :=
  { scratch with saved := fun _ => (.gpr, 1) }

example : ¬ ScratchSafe interferes aliasesProgram := by
  intro h
  exact h.savedProgram .gpr64 (.reg .gpr 1) rfl

-- Read the old SIMD value while replacing it with a GPR value.
private def replaceSlot : ParallelTransfer target :=
  ⟨[⟨.simd64, d1, slot .simd64 0⟩, ⟨.gpr64, slot .gpr64 0, x1⟩], by decide⟩

-- The next phase can write the slot again, including as part of fan-out.
private def fanOut : ParallelTransfer target :=
  ⟨[⟨.gpr64, x1, x1⟩, ⟨.gpr64, .reg ⟨2⟩, x1⟩, ⟨.gpr64, slot .gpr64 0, x1⟩], by decide⟩

example : Sequence target := [replaceSlot, fanOut]

private theorem rejectAliases (a b : Transfer target) (same : a.dst.storage = b.dst.storage) :
    ¬ ∃ p : ParallelTransfer target, p.assignments = [a, b] := by
  rintro ⟨p, h⟩
  have unique := p.unique
  simp [h, same] at unique

example : ¬ ∃ p : ParallelTransfer target,
    p.assignments = [⟨.simd64, d1, .reg ⟨2⟩⟩, ⟨.simd128, q1, .reg ⟨3⟩⟩] :=
  rejectAliases _ _ rfl

example : ¬ ∃ p : ParallelTransfer target,
    p.assignments = [⟨.gpr64, slot .gpr64 0, x1⟩, ⟨.simd64, slot .simd64 0, d1⟩] :=
  rejectAliases _ _ rfl

example (a : Transfer target) : ¬ ∃ p : ParallelTransfer target, p.assignments = [a, a] :=
  rejectAliases a a rfl

-- A stack swap keeps the SIMD save live across the GPR stack copy.
example : ParallelTransfer target :=
  ⟨[⟨.gpr64, slot .gpr64 0, slot .gpr64 8⟩,
    ⟨.simd64, slot .simd64 8, slot .simd64 0⟩], by decide⟩

example : Copies target :=
  [.loadStack (ty := .simd64) .saved ⟨0⟩,
   .loadStack (ty := .gpr64) .temporary ⟨8⟩,
   .storeStack (ty := .gpr64) ⟨0⟩ .temporary,
   .storeStack (ty := .simd64) ⟨8⟩ .saved]

private def xReg : RegisterAccess target .gpr64 := .program ⟨1⟩
private def wReg : RegisterAccess target .gpr32 := .program ⟨1⟩
private def dReg : RegisterAccess target .simd64 := .program ⟨1⟩
private def stack : StackRef .gpr64 := ⟨0⟩

example : InsertedCopy target := .mov .saved wReg

private def saved : RegisterAccess target .gpr64 := .saved

/--
error: Application type mismatch: The argument
  w1
has type
  ProgramLocation target AllocationType.gpr32
but is expected to have type
  ProgramLocation target AllocationType.gpr64
in the application
  { ty := AllocationType.gpr64, dst := x1, src := w1 }
-/
#guard_msgs in
example : Transfer target := ⟨.gpr64, x1, w1⟩

/--
error: Application type mismatch: The argument
  saved
has type
  RegisterAccess target AllocationType.gpr64
but is expected to have type
  target.ProgramRegisterAccess AllocationType.gpr64
in the application
  ProgramLocation.reg saved
-/
#guard_msgs in
example : Transfer target := ⟨.gpr64, x1, .reg saved⟩

/--
error: Application type mismatch: The argument
  wReg
has type
  RegisterAccess target AllocationType.gpr32
but is expected to have type
  RegisterAccess target AllocationType.gpr64
in the application
  InsertedCopy.mov xReg wReg
-/
#guard_msgs in
example : InsertedCopy target := .mov xReg wReg

/--
error: Application type mismatch: The argument
  dReg
has type
  RegisterAccess target AllocationType.simd64
but is expected to have type
  RegisterAccess target AllocationType.gpr64
in the application
  InsertedCopy.mov xReg dReg
-/
#guard_msgs in
example : InsertedCopy target := .mov xReg dReg

/--
error: Application type mismatch: The argument
  stack
has type
  StackRef AllocationType.gpr64
but is expected to have type
  target.StackAccess AllocationType.gpr32
in the application
  InsertedCopy.loadStack wReg stack
-/
#guard_msgs in
example : InsertedCopy target := .loadStack wReg stack

/--
error: Application type mismatch: The last
  stack
argument has type
  StackRef AllocationType.gpr64
but is expected to have type
  RegisterAccess target AllocationType.gpr64
in the application
  InsertedCopy.storeStack stack stack
-/
#guard_msgs in
example : InsertedCopy target := .storeStack (ty := .gpr64) stack stack

end CloverJIT.TransferExamples
