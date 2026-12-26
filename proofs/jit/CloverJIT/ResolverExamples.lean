import CloverJIT.ResolverProofs
import CloverJIT.TransferExamples
import CloverJIT.Verification

namespace CloverJIT.ResolverExamples

open TransferExamples

-- Independently recompute every flag before the first step and after each removal.
private def checkReadiness (ps : List (PendingAssignment target)) : Bool :=
  if h : ps = [] then true
  else
    ps.all (fun a => a.ready == ps.all (fun b => b.src.storage scratch != .program a.dst.storage)) &&
      checkReadiness (step ps h).remaining
termination_by ps.length
decreasing_by
  rw [step_length]
  exact Nat.sub_lt (List.length_pos_iff.mpr h) Nat.zero_lt_one

-- On this target a typed pair of storage identities identifies the copy
-- completely. Register and stack destinations distinguish moves from stores,
-- and saved and temporary registers have distinct numbers.
private def copyKeys (cs : Copies target) :=
  (ofCopies scratch cs).flatMap fun p => p.assignments.map fun a => (a.ty, a.dst, a.src)

private def check (phases : Sequence target) (expected : Copies target) : Bool :=
  let actual := lowerSequence phases
  copyKeys actual == copyKeys expected &&
    checkReadiness (initializePending (compose phases)) &&
    verifyRefinement (ofSchedule phases) (ofCopies scratch actual)

private def x (i : Fin 8) : ProgramLocation target .gpr64Raw := .reg ⟨i⟩
private def slot (offset : Int) : ProgramLocation target .gpr64Raw := .stack ⟨offset⟩
private def r (i : Fin 8) : RegisterAccess target .gpr64Raw := .program ⟨i⟩
private def saved : RegisterAccess target .gpr64Raw := .saved
private def temporary : RegisterAccess target .gpr64Raw := .temporary

example : check [] [] := by decide +kernel

private def swap : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, x 1, x 2⟩, ⟨.gpr64Raw, x 2, x 1⟩], by decide⟩

example : check [swap, swap] [] := by decide +kernel

-- Restoring x1 in the second phase does not change its tie-break position.
example : check
    [swap, ⟨[⟨.gpr64Raw, x 1, x 2⟩], by decide⟩, ⟨[⟨.gpr64Raw, x 2, x 4⟩, ⟨.gpr64Raw, x 1, x 3⟩], by decide⟩]
    [.mov (r 1) (r 3), .mov (r 2) (r 4)] := by decide +kernel

-- x2 remains blocked until both readers have run.
example : check
    [⟨[⟨.gpr64Raw, x 1, x 2⟩, ⟨.gpr64Raw, x 2, x 3⟩, ⟨.gpr64Raw, x 4, x 2⟩], by decide⟩]
    [.mov (r 1) (r 2), .mov (r 4) (r 2), .mov (r 2) (r 3)] := by decide +kernel

-- A store releases x0 for the load, which then feeds the remaining store.
example : check
    [⟨[⟨.gpr64Raw, slot 8, slot 0⟩, ⟨.gpr64Raw, slot 16, x 0⟩, ⟨.gpr64Raw, x 0, slot 0⟩], by decide⟩]
    [.storeStack ⟨16⟩ (r 0), .loadStack (r 0) ⟨0⟩, .storeStack ⟨8⟩ (r 0)] := by decide +kernel

-- Prefer the register destination and redirect both kinds of surviving reader.
example : check
    [⟨[⟨.gpr64Raw, slot 8, slot 0⟩, ⟨.gpr64Raw, x 0, slot 0⟩, ⟨.gpr64Raw, x 1, slot 0⟩], by decide⟩]
    [.loadStack (r 0) ⟨0⟩, .mov (r 1) (r 0), .storeStack ⟨8⟩ (r 0)] := by decide +kernel

-- Redirecting the last surviving read of slot 0 immediately releases its writer.
example : check
    [⟨[⟨.gpr64Raw, slot 0, x 2⟩, ⟨.gpr64Raw, x 0, slot 0⟩, ⟨.gpr64Raw, slot 8, slot 0⟩], by decide⟩]
    [.loadStack (r 0) ⟨0⟩, .storeStack ⟨0⟩ (r 2), .storeStack ⟨8⟩ (r 0)] := by decide +kernel

example : check [swap]
    [.mov saved (r 1), .mov (r 1) (r 2), .mov (r 2) saved] := by decide +kernel

-- Stop halfway through the swap. The residual phase still reads saved,
-- and the first step's copies trace that read back to the initial x1.
private def swapStep := step (initializePending (compose [swap])) (by intro h; cases h)

example : swapStep.copies = [.mov saved (r 1), .mov (r 1) (r 2)] := rfl
example : swapStep.remaining = [⟨.gpr64Raw, x 2, .saved, true⟩] := rfl
example : origin [ofPending scratch swapStep.remaining (by decide)] (.program (x 2).storage) =
    .scratch (scratch.saved .gpr64Raw) := rfl
example : origin (ofCopies scratch swapStep.copies ++ [ofPending scratch swapStep.remaining
    (by decide)]) (.program (x 2).storage) = .program (x 1).storage := rfl

-- Finish the first cycle before reusing saved, even with interleaved destinations.
example : check
    [⟨[⟨.gpr64Raw, x 1, x 2⟩, ⟨.gpr64Raw, x 3, x 4⟩, ⟨.gpr64Raw, x 2, x 1⟩, ⟨.gpr64Raw, x 4, x 3⟩], by decide⟩]
    [.mov saved (r 1), .mov (r 1) (r 2), .mov (r 2) saved,
     .mov saved (r 3), .mov (r 3) (r 4), .mov (r 4) saved] := by decide +kernel

-- A cycle-breaking load must redirect the old register contents to saved.
example : check
    [⟨[⟨.gpr64Raw, x 0, slot 0⟩, ⟨.gpr64Raw, slot 0, x 0⟩], by decide⟩]
    [.mov saved (r 0), .loadStack (r 0) ⟨0⟩, .storeStack ⟨0⟩ saved] := by decide +kernel

example : check
    [⟨[⟨.gpr64Raw, slot 0, slot 8⟩, ⟨.gpr64Raw, slot 8, slot 0⟩], by decide⟩]
    [.loadStack saved ⟨0⟩, .loadStack temporary ⟨8⟩,
     .storeStack ⟨0⟩ temporary, .storeStack ⟨8⟩ saved] := by decide +kernel

-- A ready stack copy precedes a blocked cycle and keeps temporary local.
example : check
    [⟨[⟨.gpr64Raw, x 0, slot 0⟩, ⟨.gpr64Raw, slot 0, x 0⟩, ⟨.gpr64Raw, slot 8, slot 0⟩], by decide⟩]
    [.loadStack temporary ⟨0⟩, .storeStack ⟨8⟩ temporary,
     .mov saved (r 0), .loadStack (r 0) ⟨0⟩, .storeStack ⟨0⟩ saved] := by decide +kernel

-- Composition exposes a shared stack origin across two SIMD phases.
example : check
    [⟨[⟨.simd64, .reg ⟨1⟩, .stack ⟨0⟩⟩], by decide⟩,
     ⟨[⟨.simd64, .reg ⟨2⟩, .reg ⟨1⟩⟩, ⟨.simd64, .stack ⟨8⟩, .reg ⟨1⟩⟩], by decide⟩]
    [.loadStack (ty := .simd64) (.program ⟨1⟩) ⟨0⟩,
     .mov (ty := .simd64) (.program ⟨2⟩) (.program ⟨1⟩),
     .storeStack (ty := .simd64) ⟨8⟩ (.program ⟨1⟩)] := by decide +kernel

-- A save and a temporary add two scratch writes to these two program writes.
private def mixed : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, slot 0, slot 8⟩, ⟨.simd64, .stack ⟨8⟩, .stack ⟨0⟩⟩], by decide⟩

example : check [mixed]
    [.loadStack (ty := .simd64) .saved ⟨0⟩, .loadStack temporary ⟨8⟩,
     .storeStack ⟨0⟩ temporary, .storeStack (ty := .simd64) ⟨8⟩ .saved] := by decide +kernel

example : Refines (ofSchedule [(compose [mixed]).val]) (ofCopies scratch (lowerSequence [mixed])) :=
  resolve_refines scratch_safe interferes_refl _ ((inferTypes_isSome_iff _).mp rfl)

example : programWrites scratch (lowerSequence [mixed]) = [.stack 0 8, .stack 8 8] :=
  by decide +kernel

example : countWrites scratch (lowerSequence [mixed]) (.stack 0 8) = 1 := by
  rw [lowerSequence, resolve_countWrites]
  rfl

-- An invalid list with stale flags and two writes to the same register.
-- Even the missing-reader fallback preserves multiplicity across width aliases.
private def malformed : List (PendingAssignment target) :=
  [⟨.gpr64Raw, x 1, .program (x 2), false⟩,
   ⟨.gpr32Raw, .reg ⟨1⟩, .program (.reg ⟨3⟩), false⟩]

example : countWrites scratch (resolvePending malformed) (.reg .gpr 1) = 2 := by
  rw [countWrites_eq, (resolvePending_writes scratch malformed).count_eq]
  rfl

end CloverJIT.ResolverExamples
