import CloverJIT.Resolver

namespace CloverJIT

structure InstructionId where
  index : Nat
  deriving DecidableEq, Repr

structure BlockId where
  index : Nat
  deriving DecidableEq, Repr

/-- Original instructions are opaque, including original moves, loads and stores. -/
structure Instruction (T : Type) where
  id     : InstructionId
  before : T

structure Edge (T : Type) where
  target : BlockId
  moves  : T

inductive AllocatedTerminator (T : Target) where
  | unconditionalBranch (id : InstructionId) (exit : Sequence T) (edge : Edge (Sequence T))
  | conditionalBranch (id : InstructionId) (exit : Sequence T) (trueEdge falseEdge : Edge (Sequence T))
  | terminal (id : InstructionId)

structure AllocatedBlock (T : Target) where
  entry            : Sequence T
  body             : List (Instruction (Sequence T))
  beforeTerminator : Sequence T
  terminator       : AllocatedTerminator T

inductive Arm where
  | unconditional
  | trueEdge
  | falseEdge
  deriving DecidableEq, Repr

inductive Terminator (E : Type) where
  | unconditionalBranch (id : InstructionId) (edge : E)
  | conditionalBranch (id : InstructionId) (trueEdge falseEdge : E)
  | terminal (id : InstructionId)
  deriving DecidableEq, Repr

def Terminator.map {E F : Type} (f : Arm → E → F) : Terminator E → Terminator F
  | .unconditionalBranch id e => .unconditionalBranch id (f .unconditional e)
  | .conditionalBranch id t e => .conditionalBranch id (f .trueEdge t) (f .falseEdge e)
  | .terminal id => .terminal id

def Terminator.atArm {E : Type} (t : Terminator E) (arm : Arm) : Option E :=
  match t, arm with
  | .unconditionalBranch _ e, .unconditional => some e
  | .conditionalBranch _ e _, .trueEdge => some e
  | .conditionalBranch _ _ e, .falseEdge => some e
  | _, _ => none

structure Block (T E : Type) where
  body             : List (Instruction T)
  beforeTerminator : T
  terminator       : Terminator E

abbrev TransferBlock (T : Type) := Block T (Edge T)
abbrev ScheduledBlock (T : Target) := TransferBlock (Sequence T)
abbrev MaterializedBlock (T : Target) := TransferBlock (Copies T)
abbrev DescribedBlock (T : Target) := TransferBlock (TransferEffect T)

def Block.map {T U : Type} (f : T → U) (b : TransferBlock T) : TransferBlock U where
  body := b.body.map fun i => ⟨i.id, f i.before⟩
  beforeTerminator := f b.beforeTerminator
  terminator := b.terminator.map fun _ e => ⟨e.target, f e.moves⟩

inductive Position where
  | body (index : Nat)
  | beforeTerminator
  | edge (arm : Arm)
  deriving DecidableEq, Repr

/-- An absent position differs from a present position with no transfers. -/
def Block.atPosition {T : Type} (b : TransferBlock T) : Position → Option T
  | .body i => b.body[i]?.map Instruction.before
  | .beforeTerminator => some b.beforeTerminator
  | .edge arm => (b.terminator.atArm arm).map Edge.moves

variable {T : Target}

private def scheduleEdge (exit : Sequence T) (edge : Edge (Sequence T)) : Edge (Sequence T) :=
  { edge with moves := exit ++ edge.moves }

private def scheduleTerminator : AllocatedTerminator T → Terminator (Edge (Sequence T))
  | .unconditionalBranch id exit e => .unconditionalBranch id (scheduleEdge exit e)
  | .conditionalBranch id exit t e =>
    .conditionalBranch id (scheduleEdge exit t) (scheduleEdge exit e)
  | .terminal id => .terminal id

/-- Entry precedes the first original instruction, which may itself be the terminator. -/
def schedule (b : AllocatedBlock T) : ScheduledBlock T :=
  let term := scheduleTerminator b.terminator
  match b.body with
  | [] => ⟨[], b.entry ++ b.beforeTerminator, term⟩
  | i :: rest =>
    ⟨{ i with before := b.entry ++ i.before } :: rest, b.beforeTerminator, term⟩

def materialize (b : AllocatedBlock T) : MaterializedBlock T :=
  Block.map lowerSequence (schedule b)

end CloverJIT
