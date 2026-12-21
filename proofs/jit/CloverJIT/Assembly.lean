import CloverJIT.Block

namespace CloverJIT

inductive LoweredArm where
  | direct (target : BlockId)
  | viaHelper (copies : Copies) (target : BlockId)

def lowerArm (edge : Edge Copies) : LoweredArm :=
  if (edge.moves .gpr).isEmpty && (edge.moves .simd).isEmpty then
    .direct edge.target
  else
    .viaHelper edge.moves edge.target

def assembleBlock (b : MaterializedBlock) : Block Copies LoweredArm where
  body := b.body
  beforeTerminator := b.beforeTerminator
  terminator := b.terminator.map fun _ edge => lowerArm edge

inductive EmissionBlockId where
  | original (id : BlockId)
  | helper (source : BlockId) (arm : Arm)
  deriving DecidableEq, Repr

/-- A helper always branches to an original block after its copies. -/
structure HelperBlock where
  copies : Copies
  target : BlockId

def LoweredArm.next (source : BlockId) (arm : Arm) : LoweredArm → EmissionBlockId
  | .direct target => .original target
  | .viaHelper _ _ => .helper source arm

def LoweredArm.helper : LoweredArm → Option HelperBlock
  | .direct _ => none
  | .viaHelper copies target => some ⟨copies, target⟩

abbrev AllocatedCFG := BlockId → Option AllocatedBlock
abbrev EmissionCFG := BlockId → Option (Block Copies LoweredArm)

def transformCFG (cfg : AllocatedCFG) : EmissionCFG :=
  fun id => (cfg id).map (assembleBlock ∘ materialize)

def lookupOriginal (cfg : EmissionCFG) (source : BlockId) :
    Option (Block Copies EmissionBlockId) :=
  (cfg source).map fun b =>
    { body := b.body
      beforeTerminator := b.beforeTerminator
      terminator := b.terminator.map (LoweredArm.next source) }

def lookupHelper (cfg : EmissionCFG) (source : BlockId) (arm : Arm) : Option HelperBlock :=
  (cfg source).bind fun b => (b.terminator.atArm arm).bind LoweredArm.helper

/-- The immediate successor in the projected terminator. -/
def nextAt (cfg : EmissionCFG) (source : BlockId) (arm : Arm) : Option EmissionBlockId :=
  (lookupOriginal cfg source).bind fun b => b.terminator.atArm arm

/-- Recover the logical edge by following the emitted target, including
    the copies and final branch of a helper if the terminator names one. -/
def followArm (cfg : EmissionCFG) (source : BlockId) (arm : Arm) : Option (Edge Copies) := do
  match ← nextAt cfg source arm with
  | .original target => return ⟨target, fun _ => []⟩
  | .helper owner side =>
    let h ← lookupHelper cfg owner side
    return ⟨h.target, h.copies⟩

end CloverJIT
