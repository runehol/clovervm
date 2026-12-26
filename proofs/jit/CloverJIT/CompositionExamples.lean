import CloverJIT.CompositionProofs
import CloverJIT.TransferExamples
import CloverJIT.Verification

namespace CloverJIT.CompositionExamples

open TransferExamples

private def verified {T : Target} (s : Sequence T) :=
  verifyRefinement (ofSchedule s) (ofSchedule [(compose s).val])

private def x1 : ProgramLocation target .gpr64Raw := .reg ⟨1⟩
private def x2 : ProgramLocation target .gpr64Raw := .reg ⟨2⟩
private def x3 : ProgramLocation target .gpr64Raw := .reg ⟨3⟩
private def x4 : ProgramLocation target .gpr64Raw := .reg ⟨4⟩
private def slot : ProgramLocation target .gpr64Raw := .stack ⟨0⟩

private def gpr (dst src : ProgramLocation target .gpr64Raw) : Transfer target :=
  ⟨.gpr64Raw, dst, src⟩

private def identities : ParallelTransfer target :=
  ⟨[gpr x1 x1, gpr slot slot], by decide⟩

example : (compose (T := target) []).val.assignments = [] := rfl
example : verified (T := target) [] = true := rfl
example : (compose [identities]).val.assignments = [] := rfl
example : verified [identities] = true := rfl

private def swap : ParallelTransfer target :=
  ⟨[gpr x1 x2, gpr x2 x1], by decide⟩

example : (compose [swap, swap]).val.assignments = [] := rfl
example : verified [swap, swap] = true := rfl

-- Restoring x1 cancels its write. Both remaining destinations read the initial x1.
private def fanOut : Sequence target :=
  [swap, ⟨[gpr x3 x2, gpr x1 x2], by decide⟩]

example : (compose fanOut).val.assignments = [gpr x2 x1, gpr x3 x1] := rfl
example : verified fanOut = true := rfl

-- Even though x1 is restored in phase two, its first write precedes x2's.
private def reinsert : Sequence target :=
  [swap, ⟨[gpr x1 x2], by decide⟩, ⟨[gpr x2 x4, gpr x1 x3], by decide⟩]

example : (compose reinsert).val.assignments = [gpr x1 x3, gpr x2 x4] := rfl
example : verified reinsert = true := rfl

private def spillThenFixed : Sequence target :=
  [⟨[gpr slot x2], by decide⟩, ⟨[gpr x1 slot], by decide⟩]

example : (compose spillThenFixed).val.assignments = [gpr slot x2, gpr x1 x2] := rfl
example : verified spillThenFixed = true := rfl

-- Each read sees the value at phase entry, including the original SIMD value.
private def retypedSlot : Sequence target :=
  [⟨[⟨.simd64, .reg ⟨0⟩, .stack ⟨0⟩⟩, gpr slot x1], by decide⟩,
   ⟨[gpr x2 slot, ⟨.simd64, .stack ⟨0⟩, .reg ⟨3⟩⟩], by decide⟩,
   ⟨[⟨.simd64, .reg ⟨4⟩, .stack ⟨0⟩⟩], by decide⟩]

example : (compose retypedSlot).val.assignments =
    [⟨.simd64, .reg ⟨0⟩, .stack ⟨0⟩⟩, ⟨.simd64, .stack ⟨0⟩, .reg ⟨3⟩⟩,
     gpr x2 x1, ⟨.simd64, .reg ⟨4⟩, .reg ⟨3⟩⟩] := rfl
example : verified retypedSlot = true := rfl

example : TypeConsistent [(compose retypedSlot).val] := by
  apply (compose_refines retypedSlot ?_).consistent
  exact (inferTypes_isSome_iff (ofSchedule retypedSlot)).mp rfl

-- w1 and x1 denote one destination. The final writer determines its width.
private def widenedDestination : Sequence target :=
  [⟨[⟨.gpr32Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩], by decide⟩, ⟨[gpr x1 x3], by decide⟩]

example : (compose widenedDestination).val.assignments = [gpr x1 x3] := rfl
example : verified widenedDestination = true := rfl

private inductive SlotKind where
  | localSlot | spill

private abbrev aliasTarget : Target :=
  { target with
    StackAccess := fun ty => StackRef ty × SlotKind
    stackStorage := fun {ty} s => .stack s.1.byteOffset ty.width }

-- The source keeps its original access metadata across an aliased read.
private def aliases : Sequence aliasTarget :=
  [⟨[⟨.gpr64Raw, .stack (⟨0⟩, .localSlot), .stack (⟨8⟩, .spill)⟩], by decide⟩,
   ⟨[⟨.gpr64Raw, .reg ⟨3⟩, .stack (⟨0⟩, .spill)⟩,
     ⟨.gpr64Raw, .stack (⟨0⟩, .spill), .reg ⟨1⟩⟩], by decide⟩]

example : (compose aliases).val.assignments =
    [⟨.gpr64Raw, .stack (⟨0⟩, .spill), .reg ⟨1⟩⟩,
     ⟨.gpr64Raw, .reg ⟨3⟩, .stack (⟨8⟩, .spill)⟩] := rfl
example : verified aliases = true := rfl

private def aliasIdentity : ParallelTransfer aliasTarget :=
  ⟨[⟨.gpr64Raw, .stack (⟨0⟩, .localSlot), .stack (⟨0⟩, .spill)⟩], by decide⟩

example : (compose [aliasIdentity]).val.assignments = [] := rfl
example : verified [aliasIdentity] = true := rfl

-- The discarded read of x2 disappears. Two surviving destinations share x3.
private def overwrittenThenShared : Sequence target :=
  [⟨[gpr x1 x2], by decide⟩, ⟨[gpr x1 x3, gpr x4 x3], by decide⟩]

private def shared := compose overwrittenThenShared

example : shared.val.assignments = [gpr x1 x3, gpr x4 x3] := rfl
example : verified overwrittenThenShared = true := rfl

private def demands (s : Sequence target) :=
  (inferTypes (ofSchedule s)).map fun r => (r (.program x2.storage), r (.program x3.storage))

example : demands overwrittenThenShared = some (some .gpr64Raw, some .gpr64Raw) := rfl
example : demands [shared.val] = some (none, some .gpr64Raw) := rfl

-- Reversing the two independent copies still requires exactly the same input.
private def reversedCopies : Trace target :=
  ofCopies scratch [.mov (.program ⟨4⟩) (.program ⟨3⟩) (ty := .gpr64Raw),
                    .mov (.program ⟨1⟩) (.program ⟨3⟩) (ty := .gpr64Raw)]

example : Refines reversedCopies (ofSchedule [shared.val]) :=
  compose_optimal (s := overwrittenThenShared) ((verifyRefinement_correct _ _).mp rfl)

example : inferTypes reversedCopies = inferTypes (ofSchedule [shared.val]) :=
  shared.requirements_eq ((verifyRefinement_correct _ _).mp rfl)

end CloverJIT.CompositionExamples
