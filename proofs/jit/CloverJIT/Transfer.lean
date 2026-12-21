import Std

namespace CloverJIT

inductive RegisterClass where
  | gpr
  | simd
  deriving DecidableEq, Repr

structure ProgramRegister (cls : RegisterClass) where
  index : Nat
  deriving DecidableEq, Repr

inductive ScratchRegister (cls : RegisterClass) where
  | saved
  | temporary
  deriving DecidableEq, Repr

abbrev AnyRegister (cls : RegisterClass) :=
  ProgramRegister cls ⊕ ScratchRegister cls

/-- The class describes the use of this abstract slot within one sequence. -/
structure StackSlot (cls : RegisterClass) where
  index : Nat
  deriving DecidableEq, Repr

inductive Location (cls : RegisterClass) (R : Type) where
  | reg (r : R)
  | stack (slot : StackSlot cls)
  deriving DecidableEq, Repr

abbrev ProgramLocation (cls : RegisterClass) :=
  Location cls (ProgramRegister cls)

abbrev AnyLocation (cls : RegisterClass) :=
  Location cls (AnyRegister cls)

def ProgramLocation.embed {cls : RegisterClass} :
    ProgramLocation cls → AnyLocation cls
  | .reg r => .reg (.inl r)
  | .stack slot => .stack slot

structure Assignment (L : Type) where
  dst : L
  src : L
  deriving DecidableEq, Repr

/-- A sparse map from destinations to origins. Missing entries mean identity. -/
abbrev Provenance (L : Type) := List (Assignment L)

/-- One simultaneous phase. Sources may repeat and a write may be an identity. -/
structure ParallelTransfer (cls : RegisterClass) where
  assignments : Provenance (ProgramLocation cls)
  unique : (assignments.map Assignment.dst).Nodup
  deriving DecidableEq, Repr

abbrev CopyProvenance (cls : RegisterClass) :=
  Provenance (AnyLocation cls)

/-- Each phase reads the result of the preceding phases in list order. -/
abbrev TransferSequence (cls : RegisterClass) :=
  List (ParallelTransfer cls)

abbrev Sequence := (cls : RegisterClass) → TransferSequence cls

inductive InsertedCopy (cls : RegisterClass) where
  | mov (dst src : AnyRegister cls)
  | loadStack (dst : AnyRegister cls) (src : StackSlot cls)
  | storeStack (dst : StackSlot cls) (src : AnyRegister cls)
  deriving DecidableEq, Repr

abbrev Copies := (cls : RegisterClass) → List (InsertedCopy cls)

end CloverJIT
