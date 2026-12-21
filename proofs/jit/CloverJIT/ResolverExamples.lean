import CloverJIT.ResolverProofs

namespace CloverJIT.ResolverExamples

variable {cls : RegisterClass}

-- Independently recompute every flag before the first step and after each removal.
private def checkReadiness (ps : List (PendingAssignment cls)) : Bool :=
  if h : ps = [] then true
  else
    ps.all (fun a => a.ready == ps.all (fun b => b.src != a.dst.embed)) &&
      checkReadiness (step ps h).remaining
termination_by ps.length
decreasing_by
  rw [step_length]
  exact Nat.sub_lt (List.length_pos_iff.mpr h) Nat.zero_lt_one

-- Query both reads and writes, including destinations cancelled by composition.
private def check (phases : TransferSequence cls) (expected : List (InsertedCopy cls)) : Bool :=
  let actual := lowerSequence phases
  let agrees := fun dst => copyEffect actual dst == scheduledEffect phases dst
  actual == expected &&
    checkReadiness (initializePending (compose phases)) &&
    phases.all (fun p => p.assignments.all (fun a => agrees a.dst && agrees a.src))

private def x (i : Nat) : ProgramLocation .gpr := .reg ⟨i⟩
private def slot (i : Nat) : ProgramLocation .gpr := .stack ⟨i⟩
private def r (i : Nat) : AnyRegister .gpr := .inl ⟨i⟩
private def saved : AnyRegister .gpr := .inr .saved
private def temporary : AnyRegister .gpr := .inr .temporary

example : check (cls := .gpr) [] [] := by decide +kernel

private def swap : ParallelTransfer .gpr :=
  ⟨[⟨x 1, x 2⟩, ⟨x 2, x 1⟩], by decide⟩

example : check [swap, swap] [] := by decide +kernel

-- Restoring x1 in the second phase does not change its tie-break position.
example : check
    [swap, ⟨[⟨x 1, x 2⟩], by decide⟩, ⟨[⟨x 2, x 4⟩, ⟨x 1, x 3⟩], by decide⟩]
    [.mov (r 1) (r 3), .mov (r 2) (r 4)] := by decide +kernel

-- x2 remains blocked until both readers have run.
example : check
    [⟨[⟨x 1, x 2⟩, ⟨x 2, x 3⟩, ⟨x 4, x 2⟩], by decide⟩]
    [.mov (r 1) (r 2), .mov (r 4) (r 2), .mov (r 2) (r 3)] := by decide +kernel

-- A store releases x0 for the load, which then feeds the remaining store.
example : check
    [⟨[⟨slot 1, slot 0⟩, ⟨slot 2, x 0⟩, ⟨x 0, slot 0⟩], by decide⟩]
    [.storeStack ⟨2⟩ (r 0), .loadStack (r 0) ⟨0⟩, .storeStack ⟨1⟩ (r 0)] := by decide +kernel

-- Prefer the register destination and redirect both kinds of surviving reader.
example : check
    [⟨[⟨slot 1, slot 0⟩, ⟨x 0, slot 0⟩, ⟨x 1, slot 0⟩], by decide⟩]
    [.loadStack (r 0) ⟨0⟩, .mov (r 1) (r 0), .storeStack ⟨1⟩ (r 0)] := by decide +kernel

-- Redirecting the last surviving read of slot 0 immediately releases its writer.
example : check
    [⟨[⟨slot 0, x 2⟩, ⟨x 0, slot 0⟩, ⟨slot 1, slot 0⟩], by decide⟩]
    [.loadStack (r 0) ⟨0⟩, .storeStack ⟨0⟩ (r 2), .storeStack ⟨1⟩ (r 0)] := by decide +kernel

example : check [swap]
    [.mov saved (r 1), .mov (r 1) (r 2), .mov (r 2) saved] := by decide +kernel

-- Stop halfway through the swap. The residual phase still reads saved,
-- and the first step's copies trace that read back to the initial x1.
private def swapStep : StepResult .gpr :=
  step (initializePending (compose [swap])) (by decide)

example : swapStep.copies = [.mov saved (r 1), .mov (r 1) (r 2)] := by decide
example : swapStep.remaining = [⟨x 2, .reg saved, true⟩] := by decide
example : pendingEffect swapStep.remaining (x 2) = .reg saved := by decide
example : origin (swapStep.copies.map copyPhase ++ [pendingPhase swapStep.remaining])
    (x 2).embed = (x 1).embed := by decide

-- Finish the first cycle before reusing saved, even with interleaved destinations.
example : check
    [⟨[⟨x 1, x 2⟩, ⟨x 3, x 4⟩, ⟨x 2, x 1⟩, ⟨x 4, x 3⟩], by decide⟩]
    [.mov saved (r 1), .mov (r 1) (r 2), .mov (r 2) saved,
     .mov saved (r 3), .mov (r 3) (r 4), .mov (r 4) saved] := by decide +kernel

-- A cycle-breaking load must redirect the old register contents to saved.
example : check
    [⟨[⟨x 0, slot 0⟩, ⟨slot 0, x 0⟩], by decide⟩]
    [.mov saved (r 0), .loadStack (r 0) ⟨0⟩, .storeStack ⟨0⟩ saved] := by decide +kernel

example : check
    [⟨[⟨slot 0, slot 1⟩, ⟨slot 1, slot 0⟩], by decide⟩]
    [.loadStack saved ⟨0⟩, .loadStack temporary ⟨1⟩,
     .storeStack ⟨0⟩ temporary, .storeStack ⟨1⟩ saved] := by decide +kernel

-- A ready stack copy precedes a blocked cycle and keeps temporary local.
example : check
    [⟨[⟨x 0, slot 0⟩, ⟨slot 0, x 0⟩, ⟨slot 1, slot 0⟩], by decide⟩]
    [.loadStack temporary ⟨0⟩, .storeStack ⟨1⟩ temporary,
     .mov saved (r 0), .loadStack (r 0) ⟨0⟩, .storeStack ⟨0⟩ saved] := by decide +kernel

-- Composition exposes a shared stack origin across two SIMD phases.
example : check (cls := .simd)
    [⟨[⟨.reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩,
     ⟨[⟨.reg ⟨2⟩, .reg ⟨1⟩⟩, ⟨.stack ⟨1⟩, .reg ⟨1⟩⟩], by decide⟩]
    [.loadStack (.inl ⟨1⟩) ⟨0⟩, .mov (.inl ⟨2⟩) (.inl ⟨1⟩),
     .storeStack ⟨1⟩ (.inl ⟨1⟩)] := by decide +kernel

end CloverJIT.ResolverExamples
