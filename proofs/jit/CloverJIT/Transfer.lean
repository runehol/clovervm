import Std

namespace CloverJIT

/-- Only the target knows how to construct an access or interpret its type.
    Storage identity forgets the access type and any addressing metadata. -/
structure Target where
  TransferType : Type
  ProgramStorage : Type
  AnyStorage : Type
  transferTypeEq : DecidableEq TransferType
  programStorageEq : DecidableEq ProgramStorage
  anyStorageEq : DecidableEq AnyStorage
  ProgramRegisterAccess : TransferType → Type
  StackAccess : TransferType → Type
  registerStorage : ∀ {ty}, ProgramRegisterAccess ty → ProgramStorage
  stackStorage : ∀ {ty}, StackAccess ty → ProgramStorage
  embed : ProgramStorage → AnyStorage
  embed_injective : ∀ {a b}, embed a = embed b → a = b

attribute [instance] Target.transferTypeEq Target.programStorageEq Target.anyStorageEq

inductive ProgramLocation (T : Target) (ty : T.TransferType) where
  | reg (access : T.ProgramRegisterAccess ty)
  | stack (access : T.StackAccess ty)

inductive RegisterAccess (T : Target) (ty : T.TransferType) where
  | program (r : T.ProgramRegisterAccess ty)
  | saved
  | temporary

structure Scratch (T : Target) where
  saved : T.TransferType → T.AnyStorage
  temporary : T.TransferType → T.AnyStorage

abbrev Interference (T : Target) := T.AnyStorage → T.AnyStorage → Prop

variable {T : Target} {ty : T.TransferType}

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

end CloverJIT
