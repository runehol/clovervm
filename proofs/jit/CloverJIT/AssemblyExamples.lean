import CloverJIT.AssemblyProofs
import CloverJIT.TransferExamples

namespace CloverJIT.AssemblyExamples

open TransferExamples

private def swap : Sequence target :=
  [⟨[⟨.gpr64Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩]

private def simdLoad : Sequence target :=
  [⟨[⟨.simd64, .reg ⟨3⟩, .stack ⟨0⟩⟩], by decide⟩]

-- A single parallel phase reads the incoming SIMD value before the GPR store.
private def reuse : Sequence target :=
  [⟨[⟨.gpr64Raw, .stack ⟨0⟩, .reg ⟨1⟩⟩, ⟨.simd64, .reg ⟨0⟩, .stack ⟨0⟩⟩], by decide⟩]

private def block (term : AllocatedTerminator target) : AllocatedBlock target :=
  ⟨[], [], [], term⟩

private def splitSwap := block (.conditionalBranch ⟨14⟩ swap ⟨⟨1⟩, swap⟩ ⟨⟨0⟩, []⟩)

private def input : AllocatedCFG target
  | ⟨0⟩ => some (block (.terminal ⟨10⟩))
  | ⟨1⟩ => some (block (.unconditionalBranch ⟨11⟩ [] ⟨⟨0⟩, []⟩))
  | ⟨2⟩ => some (block (.unconditionalBranch ⟨12⟩ simdLoad ⟨⟨2⟩, []⟩))
  | ⟨3⟩ => some (block (.conditionalBranch ⟨13⟩ [] ⟨⟨0⟩, swap⟩ ⟨⟨0⟩, simdLoad⟩))
  | ⟨4⟩ => some splitSwap
  | ⟨5⟩ => some (block (.unconditionalBranch ⟨15⟩ [] ⟨⟨1⟩, reuse⟩))
  | _ => none

private def keys (cs : Copies target) :=
  (ofCopies scratch cs).flatMap fun p => p.assignments.map fun a => (a.ty, a.dst, a.src)

private def x (i : Fin 8) : RegisterAccess target .gpr64Raw := .program ⟨i⟩

private def out := transformCFG input

-- Neither a missing source nor a terminal can own helpers.
example : lookupOriginal out ⟨6⟩ = none := rfl
example (arm : Arm) : lookupHelper out ⟨6⟩ arm = none := rfl
example (arm : Arm) : lookupHelper out ⟨0⟩ arm = none := by cases arm <;> rfl
example : (lookupOriginal out ⟨0⟩).map Block.terminator = some (.terminal ⟨10⟩) := rfl

-- A direct branch has no helper, but following it yields a present edge.
example : nextAt out ⟨1⟩ .unconditional = some (.original ⟨0⟩) := by decide +kernel
example : (lookupHelper out ⟨1⟩ .unconditional).isSome = false := by decide +kernel
example : (followArm out ⟨1⟩ .unconditional).map (fun e => keys e.moves) = some [] :=
  by decide +kernel

-- SIMD copies alone require a helper. Its final jump returns to the source.
example : nextAt out ⟨2⟩ .unconditional = some (.helper ⟨2⟩ .unconditional) := by decide +kernel
example : (lookupHelper out ⟨2⟩ .unconditional).map HelperBlock.target = some ⟨2⟩ :=
  by decide +kernel
example : (lookupHelper out ⟨2⟩ .unconditional).map (fun h => keys h.copies) =
    some (keys [.loadStack (ty := .simd64) (.program ⟨3⟩) ⟨0⟩]) := by decide +kernel

-- Two arms to the same target still own distinct helpers.
example : (lookupOriginal out ⟨3⟩).map Block.terminator =
    some (.conditionalBranch ⟨13⟩ (.helper ⟨3⟩ .trueEdge) (.helper ⟨3⟩ .falseEdge)) :=
  by decide +kernel
example : (followArm out ⟨3⟩ .trueEdge).map Edge.target = some ⟨0⟩ := by decide +kernel
example : (followArm out ⟨3⟩ .falseEdge).map Edge.target = some ⟨0⟩ := by decide +kernel
example : (lookupHelper out ⟨3⟩ .unconditional).isSome = false := by decide +kernel

-- Both arms demand x1. Only the false arm retains changed origins.
private def armSummary (arm : Arm) := do
  let s ← splitSwap.phasesAt (.edge arm)
  let summary ← SparseState.summarize (ofSchedule s)
  return (summary.requirements (.program (.reg .gpr 1)), summary.origins.entries.length)

example : armSummary .trueEdge = some (some .gpr64Raw, 0) := by decide +kernel
example : armSummary .falseEdge = some (some .gpr64Raw, 2) := by decide +kernel

-- The common exit swap cancels only on the true arm.
example : (lookupOriginal out ⟨4⟩).map Block.terminator =
    some (.conditionalBranch ⟨14⟩ (.original ⟨1⟩) (.helper ⟨4⟩ .falseEdge)) :=
  by decide +kernel
example : (lookupHelper out ⟨4⟩ .trueEdge).isSome = false := by decide +kernel
example : (followArm out ⟨4⟩ .falseEdge).map (fun e => keys e.moves) =
    some (keys [.mov .saved (x 1), .mov (x 1) (x 2), .mov (x 2) .saved]) := by decide +kernel

-- The helper must load before overwriting the shared stack cell.
example : (lookupHelper out ⟨5⟩ .unconditional).map (fun h => keys h.copies) =
    some (keys [.loadStack (ty := .simd64) (.program ⟨0⟩) ⟨0⟩,
      .storeStack ⟨0⟩ (x 1)]) := by decide +kernel

-- Check closure for the whole fixture, including the backedge through a helper.
example : EmittedTargetsResolve out := by
  apply transformCFG_targets
  intro source b present arm target edge
  unfold input at present
  split at present <;> cases present <;> cases arm <;>
    simp [splitSwap, block, AllocatedTerminator.targets, Terminator.atArm] at edge <;>
    subst target <;> rfl

end CloverJIT.AssemblyExamples
