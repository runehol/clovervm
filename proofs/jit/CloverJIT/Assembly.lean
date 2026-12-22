import CloverJIT.Block

namespace CloverJIT

variable {T : Target}

inductive LoweredArm (T : Target) where
  | direct (target : BlockId)
  | viaHelper (copies : Copies T) (target : BlockId)

def lowerArm (edge : Edge (Copies T)) : LoweredArm T :=
  if edge.moves.isEmpty then
    .direct edge.target
  else
    .viaHelper edge.moves edge.target

def assembleBlock (b : MaterializedBlock T) : Block (Copies T) (LoweredArm T) where
  body := b.body
  beforeTerminator := b.beforeTerminator
  terminator := b.terminator.map fun _ edge => lowerArm edge

inductive EmissionBlockId where
  | original (id : BlockId)
  | helper (source : BlockId) (arm : Arm)
  deriving DecidableEq, Repr

/-- A helper always branches to an original block after its copies. -/
structure HelperBlock (T : Target) where
  copies : Copies T
  target : BlockId

def LoweredArm.next (source : BlockId) (arm : Arm) : LoweredArm T → EmissionBlockId
  | .direct target => .original target
  | .viaHelper _ _ => .helper source arm

def LoweredArm.helper : LoweredArm T → Option (HelperBlock T)
  | .direct _ => none
  | .viaHelper copies target => some ⟨copies, target⟩

abbrev AllocatedCFG (T : Target) := BlockId → Option (AllocatedBlock T)
abbrev EmissionCFG (T : Target) := BlockId → Option (Block (Copies T) (LoweredArm T))

def transformCFG (cfg : AllocatedCFG T) : EmissionCFG T :=
  fun id => (cfg id).map (assembleBlock ∘ materialize)

def projectOriginal (source : BlockId) (b : Block (Copies T) (LoweredArm T)) :
    Block (Copies T) EmissionBlockId where
  body := b.body
  beforeTerminator := b.beforeTerminator
  terminator := b.terminator.map (LoweredArm.next source)

def projectHelper (arm : Arm) (b : Block (Copies T) (LoweredArm T)) : Option (HelperBlock T) :=
  (b.terminator.atArm arm).bind LoweredArm.helper

def lookupOriginal (cfg : EmissionCFG T) (source : BlockId) :
    Option (Block (Copies T) EmissionBlockId) :=
  (cfg source).map (projectOriginal source)

def lookupHelper (cfg : EmissionCFG T) (source : BlockId) (arm : Arm) : Option (HelperBlock T) :=
  (cfg source).bind (projectHelper arm)

/-- The immediate successor in the projected terminator. -/
def nextAt (cfg : EmissionCFG T) (source : BlockId) (arm : Arm) : Option EmissionBlockId :=
  (lookupOriginal cfg source).bind fun b => b.terminator.atArm arm

/-- Recover the logical edge by following the emitted target, including
    the copies and final branch of a helper if the terminator names one. -/
def followArm (cfg : EmissionCFG T) (source : BlockId) (arm : Arm) : Option (Edge (Copies T)) := do
  match ← nextAt cfg source arm with
  | .original target => return ⟨target, []⟩
  | .helper owner side =>
    let h ← lookupHelper cfg owner side
    return ⟨h.target, h.copies⟩

end CloverJIT
