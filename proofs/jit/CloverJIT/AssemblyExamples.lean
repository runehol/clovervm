import CloverJIT.AssemblyProofs

namespace CloverJIT.AssemblyExamples

private def empty : Sequence := fun _ => []

private def swap : Sequence
  | .gpr => [⟨[⟨.reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩]
  | .simd => []

private def simdLoad : Sequence
  | .gpr => []
  | .simd => [⟨[⟨.reg ⟨3⟩, .stack ⟨0⟩⟩], by decide⟩]

private def block (term : AllocatedTerminator) : AllocatedBlock :=
  ⟨empty, [], empty, term⟩

private def input : AllocatedCFG
  | ⟨0⟩ => some (block (.terminal ⟨10⟩))
  | ⟨1⟩ => some (block (.unconditionalBranch ⟨11⟩ empty ⟨⟨0⟩, empty⟩))
  | ⟨2⟩ => some (block (.unconditionalBranch ⟨12⟩ simdLoad ⟨⟨2⟩, empty⟩))
  | ⟨3⟩ => some (block (.conditionalBranch ⟨13⟩ empty ⟨⟨0⟩, swap⟩ ⟨⟨0⟩, simdLoad⟩))
  | ⟨4⟩ => some (block (.conditionalBranch ⟨14⟩ swap ⟨⟨1⟩, swap⟩ ⟨⟨0⟩, empty⟩))
  | _ => none

private def out := transformCFG input

-- Neither a missing source nor a terminal can own helpers.
example : lookupOriginal out ⟨5⟩ = none := rfl
example (arm : Arm) : lookupHelper out ⟨5⟩ arm = none := rfl
example (arm : Arm) : lookupHelper out ⟨0⟩ arm = none := by cases arm <;> rfl
example : (lookupOriginal out ⟨0⟩).map Block.terminator = some (.terminal ⟨10⟩) := rfl

-- A direct branch has no helper, but following it yields a present edge.
example : nextAt out ⟨1⟩ .unconditional = some (.original ⟨0⟩) := by decide +kernel
example : (lookupHelper out ⟨1⟩ .unconditional).isSome = false := by decide +kernel
example : (followArm out ⟨1⟩ .unconditional).map (fun e => e.moves .gpr) = some [] :=
  by decide +kernel

-- SIMD copies alone require a helper. Its final jump returns to the source.
example : nextAt out ⟨2⟩ .unconditional = some (.helper ⟨2⟩ .unconditional) := by decide +kernel
example : (lookupHelper out ⟨2⟩ .unconditional).map HelperBlock.target = some ⟨2⟩ :=
  by decide +kernel
example : (lookupHelper out ⟨2⟩ .unconditional).map (fun h => h.copies .gpr) = some [] :=
  by decide +kernel
example : (lookupHelper out ⟨2⟩ .unconditional).map (fun h => h.copies .simd) =
    some [.loadStack (.inl ⟨3⟩) ⟨0⟩] := by decide +kernel

-- Two arms to the same target still own distinct helpers.
example : (lookupOriginal out ⟨3⟩).map Block.terminator =
    some (.conditionalBranch ⟨13⟩ (.helper ⟨3⟩ .trueEdge) (.helper ⟨3⟩ .falseEdge)) :=
  by decide +kernel
example : (followArm out ⟨3⟩ .trueEdge).map Edge.target = some ⟨0⟩ := by decide +kernel
example : (followArm out ⟨3⟩ .falseEdge).map Edge.target = some ⟨0⟩ := by decide +kernel
example : (lookupHelper out ⟨3⟩ .unconditional).isSome = false := by decide +kernel

-- The common exit swap cancels only on the true arm.
example : (lookupOriginal out ⟨4⟩).map Block.terminator =
    some (.conditionalBranch ⟨14⟩ (.original ⟨1⟩) (.helper ⟨4⟩ .falseEdge)) :=
  by decide +kernel
example : (lookupHelper out ⟨4⟩ .trueEdge).isSome = false := by decide +kernel
example : (followArm out ⟨4⟩ .falseEdge).map (fun e => e.moves .gpr) =
    some [.mov (.inr .saved) (.inl ⟨1⟩), .mov (.inl ⟨1⟩) (.inl ⟨2⟩),
          .mov (.inl ⟨2⟩) (.inr .saved)] := by decide +kernel

-- Check closure for the whole fixture, including the backedge through a helper.
example : EmittedTargetsResolve out := by
  apply transformCFG_targets
  intro source b present arm target edge
  unfold input at present
  split at present <;> cases present <;> cases arm <;>
    simp [block, AllocatedTerminator.targets, Terminator.atArm] at edge <;>
    subst target <;> rfl

end CloverJIT.AssemblyExamples
