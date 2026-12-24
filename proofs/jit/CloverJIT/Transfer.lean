import Std

namespace CloverJIT

/-- Only the target knows how to construct an access or interpret its type.
    Storage identity forgets the access type and any addressing metadata. -/
structure Target where
  AllocationType : Type
  /-- Byte width of one whole stack access, excluding frame padding. -/
  width : AllocationType → Nat
  ProgramStorage : Type
  ScratchStorage : Type
  allocationTypeEq : DecidableEq AllocationType
  programStorageEq : DecidableEq ProgramStorage
  scratchStorageEq : DecidableEq ScratchStorage
  ProgramRegisterAccess : AllocationType → Type
  StackAccess : AllocationType → Type
  registerStorage : ∀ {ty}, ProgramRegisterAccess ty → ProgramStorage
  stackStorage : ∀ {ty}, StackAccess ty → ProgramStorage

attribute [instance] Target.allocationTypeEq Target.programStorageEq Target.scratchStorageEq

/-- Logical storage identity. The target still checks physical interference. -/
inductive AnyStorage (T : Target) where
  | program (p : T.ProgramStorage)
  | scratch (s : T.ScratchStorage)
  deriving DecidableEq

inductive ProgramLocation (T : Target) (ty : T.AllocationType) where
  | reg (access : T.ProgramRegisterAccess ty)
  | stack (access : T.StackAccess ty)

inductive RegisterAccess (T : Target) (ty : T.AllocationType) where
  | program (r : T.ProgramRegisterAccess ty)
  | saved
  | temporary

structure Scratch (T : Target) where
  saved : T.AllocationType → T.ScratchStorage
  temporary : T.AllocationType → T.ScratchStorage

abbrev Interference (T : Target) := AnyStorage T → AnyStorage T → Prop

variable {T : Target} {ty : T.AllocationType}

def ProgramLocation.storage : ProgramLocation T ty → T.ProgramStorage
  | .reg r => T.registerStorage r
  | .stack s => T.stackStorage s

def RegisterAccess.storage (scratch : Scratch T) : RegisterAccess T ty → AnyStorage T
  | .program r => .program (T.registerStorage r)
  | .saved => .scratch (scratch.saved ty)
  | .temporary => .scratch (scratch.temporary ty)

/-- On the selected accesses, storage equality captures every interference.
    The allocator supplies a reflexive interference predicate. -/
def CompatibleOn {L : Type} (interferes : Interference T)
    (storage : L → AnyStorage T) (uses : L → Prop) : Prop :=
  ∀ a b, uses a → uses b → interferes (storage a) (storage b) →
    storage a = storage b

def CompatibleStorage (interferes : Interference T)
    (uses : T.ProgramStorage → Prop) : Prop :=
  CompatibleOn interferes .program uses

/-- A temporary may be used while a save of another type is live. Within
    one role, different types may share the same storage identity. -/
structure ScratchSafe (interferes : Interference T) (scratch : Scratch T) : Prop where
  savedProgram : ∀ t p, ¬ interferes (.scratch (scratch.saved t)) (.program p)
  temporaryProgram : ∀ t p, ¬ interferes (.scratch (scratch.temporary t)) (.program p)
  savedTemporary : ∀ t u, ¬ interferes (.scratch (scratch.saved t)) (.scratch (scratch.temporary u))
  savedCompatible : CompatibleOn interferes (fun t => .scratch (scratch.saved t)) (fun _ => True)
  temporaryCompatible : CompatibleOn interferes (fun t => .scratch (scratch.temporary t)) (fun _ => True)

/-- The allocation type belongs to one assignment, even for a stack-to-stack transfer. -/
structure Transfer (T : Target) where
  ty : T.AllocationType
  dst : ProgramLocation T ty
  src : ProgramLocation T ty

/-- All sources are read before any write. Destination uniqueness is by
    storage across all allocation types. Fan-out and identities are legal. -/
structure ParallelTransfer (T : Target) where
  assignments : List (Transfer T)
  unique : (assignments.map (·.dst.storage)).Nodup

/-- Ordered phases may write the same storage again. -/
abbrev Sequence (T : Target) := List (ParallelTransfer T)

inductive InsertedCopy (T : Target) where
  | mov {ty : T.AllocationType} (dst src : RegisterAccess T ty)
  | loadStack {ty : T.AllocationType} (dst : RegisterAccess T ty) (src : T.StackAccess ty)
  | storeStack {ty : T.AllocationType} (dst : T.StackAccess ty) (src : RegisterAccess T ty)

abbrev Copies (T : Target) := List (InsertedCopy T)

end CloverJIT
