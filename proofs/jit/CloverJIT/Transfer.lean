import Std

namespace CloverJIT

/-- Only the target knows how to construct an access or interpret its type.
    Storage identity forgets the access type and any addressing metadata. -/
structure Target where
  AllocationType : Type
  ProgramStorage : Type
  AnyStorage : Type
  allocationTypeEq : DecidableEq AllocationType
  programStorageEq : DecidableEq ProgramStorage
  anyStorageEq : DecidableEq AnyStorage
  ProgramRegisterAccess : AllocationType → Type
  StackAccess : AllocationType → Type
  registerStorage : ∀ {ty}, ProgramRegisterAccess ty → ProgramStorage
  stackStorage : ∀ {ty}, StackAccess ty → ProgramStorage
  embed : ProgramStorage → AnyStorage
  embed_injective : ∀ {a b}, embed a = embed b → a = b

attribute [instance] Target.allocationTypeEq Target.programStorageEq Target.anyStorageEq

inductive ProgramLocation (T : Target) (ty : T.AllocationType) where
  | reg (access : T.ProgramRegisterAccess ty)
  | stack (access : T.StackAccess ty)

inductive RegisterAccess (T : Target) (ty : T.AllocationType) where
  | program (r : T.ProgramRegisterAccess ty)
  | saved
  | temporary

structure Scratch (T : Target) where
  saved : T.AllocationType → T.AnyStorage
  temporary : T.AllocationType → T.AnyStorage

abbrev Interference (T : Target) := T.AnyStorage → T.AnyStorage → Prop

variable {T : Target} {ty : T.AllocationType}

def ProgramLocation.storage : ProgramLocation T ty → T.ProgramStorage
  | .reg r => T.registerStorage r
  | .stack s => T.stackStorage s

def RegisterAccess.storage (scratch : Scratch T) : RegisterAccess T ty → T.AnyStorage
  | .program r => T.embed (T.registerStorage r)
  | .saved => scratch.saved ty
  | .temporary => scratch.temporary ty

/-- On the selected accesses, storage equality captures every interference.
    The allocator supplies a reflexive interference predicate. -/
def CompatibleOn {L : Type} (interferes : Interference T)
    (storage : L → T.AnyStorage) (uses : L → Prop) : Prop :=
  ∀ a b, uses a → uses b → interferes (storage a) (storage b) →
    storage a = storage b

def CompatibleStorage (interferes : Interference T)
    (uses : T.ProgramStorage → Prop) : Prop :=
  CompatibleOn interferes T.embed uses

/-- A temporary may be used while a save of another type is live. Within
    one role, different types may share the same storage identity. -/
structure ScratchSafe (interferes : Interference T) (scratch : Scratch T) : Prop where
  savedProgram : ∀ t p, ¬ interferes (scratch.saved t) (T.embed p)
  temporaryProgram : ∀ t p, ¬ interferes (scratch.temporary t) (T.embed p)
  savedTemporary : ∀ t u, ¬ interferes (scratch.saved t) (scratch.temporary u)
  savedCompatible : CompatibleOn interferes scratch.saved (fun _ => True)
  temporaryCompatible : CompatibleOn interferes scratch.temporary (fun _ => True)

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
