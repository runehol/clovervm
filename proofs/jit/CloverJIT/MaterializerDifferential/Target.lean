import CloverJIT.AArch64
import CloverJIT.Transfer
import CloverJIT.StackLocation

namespace CloverJIT.MaterializerDifferential

open AArch64

inductive StackArea where
  | incomingParameter | frameHeader | spillSlot | outgoingCallArgument
  deriving DecidableEq, Hashable

abbrev Cell := StackLocation StackArea

structure StackAccess (ty : AllocationType) where
  index : Nat
  location : Cell

inductive Storage where
  | reg (cls : RegisterClass) (index : Fin 64)
  | stack (location : Cell) (size : Nat)
  deriving DecidableEq

abbrev target : Target where
  AllocationType := AllocationType
  width := AllocationType.width
  ProgramStorage := Storage
  ScratchStorage := RegisterClass × Fin 64
  allocationTypeEq := inferInstance
  programStorageEq := inferInstance
  scratchStorageEq := inferInstance
  ProgramRegisterAccess := fun _ => Fin 64
  StackAccess := StackAccess
  registerStorage := fun {ty} r => .reg ty.registerClass r
  stackStorage := fun {ty} s => .stack s.location ty.width

def typeLetter : AllocationType → String
  | .gpr32Raw => "w"
  | .gpr64Raw => "x"
  | .gpr64Tagged => "t"
  | .simd64 => "d"
  | .simd128 => "q"

/-- Register aliases already have equal storage keys. Distinct stack keys
    must be disjoint throughout an uninterrupted transfer sequence. -/
def partialOverlap : Storage → Storage → Bool
  | .stack a n, .stack b m =>
    a.area == b.area && (a != b || n != m) &&
      decide (a.byteOffset < b.byteOffset + m ∧ b.byteOffset < a.byteOffset + n)
  | _, _ => false

end CloverJIT.MaterializerDifferential
