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

inductive Storage (Index : Type) where
  | reg (cls : RegisterClass) (index : Index)
  | stack (start : Int) (size : Nat)
  deriving DecidableEq

def embed : Storage (Fin 8) → Storage Nat
  | .reg cls i => .reg cls i.val
  | .stack start size => .stack start size

abbrev target : Target where
  AllocationType := AllocationType
  ProgramStorage := Storage (Fin 8)
  AnyStorage := Storage Nat
  allocationTypeEq := inferInstance
  programStorageEq := inferInstance
  anyStorageEq := inferInstance
  ProgramRegisterAccess := RegisterRef
  StackAccess := StackRef
  registerStorage := fun {ty} r => .reg ty.registerClass r.index
  stackStorage := fun {ty} s => .stack s.byteOffset ty.width
  embed := embed
  embed_injective := by
    intro a b
    cases a <;> cases b <;> simp [embed, Fin.ext_iff]

def interferes : Interference target
  | .stack a n, .stack b m => a = b ∧ n = m ∨ (a < b + m ∧ b < a + n)
  | a, b => a = b

example (a : target.AnyStorage) : interferes a a := by
  cases a <;> simp [interferes]

def scratch : Scratch target where
  saved t := .reg t.registerClass (if t.registerClass = .gpr then 16 else 30)
  temporary t := .reg t.registerClass (if t.registerClass = .gpr then 17 else 31)

example : ScratchSafe interferes scratch where
  savedProgram := by
    intro t p
    cases p <;> cases t <;> simp [scratch, embed, interferes, AllocationType.registerClass] <;> omega
  temporaryProgram := by
    intro t p
    cases p <;> cases t <;> simp [scratch, embed, interferes, AllocationType.registerClass] <;> omega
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
    target.embed x1.storage := rfl

private def slot (ty : AllocationType) (offset : Int) : ProgramLocation target ty :=
  .stack ⟨offset⟩

example : (slot .gpr64 0).storage = (slot .simd64 0).storage := rfl

private def pairCompatible (a b : target.ProgramStorage) : Prop :=
  CompatibleStorage (T := target) interferes (fun p => p = a ∨ p = b)

example : ¬ pairCompatible (slot .gpr32 0).storage (slot .gpr64 0).storage := by
  intro h
  have same := h _ _ (.inl rfl) (.inr rfl) (by simp [slot, ProgramLocation.storage,
    target, embed, interferes, AllocationType.width])
  exact (by decide : target.embed (slot .gpr32 0).storage ≠
    target.embed (slot .gpr64 0).storage) same

example : pairCompatible (slot .gpr64 0).storage (slot .simd64 8).storage := by
  rintro a b (rfl | rfl) (rfl | rfl) <;>
    simp [slot, ProgramLocation.storage, target, embed, interferes, AllocationType.width]

example : (RegisterAccess.saved (T := target) (ty := .gpr32)).storage scratch =
    (RegisterAccess.saved (T := target) (ty := .gpr64)).storage scratch := rfl

private def badScratch : Scratch target :=
  { scratch with temporary := fun t => if t = .gpr32 then .reg .gpr 16 else scratch.temporary t }

example : ¬ ScratchSafe interferes badScratch := by
  intro h
  exact h.savedTemporary .gpr64 .gpr32 rfl

end CloverJIT.TransferExamples
