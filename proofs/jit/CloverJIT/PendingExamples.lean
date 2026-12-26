import CloverJIT.Pending
import CloverJIT.CompositionProofs
import CloverJIT.TransferExamples

namespace CloverJIT.PendingExamples

open AArch64 TransferExamples

-- The GPR write waits for both SIMD loads. Tied loads keep their input order.
private def sharedSlot : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, .stack ⟨0⟩, .reg ⟨1⟩⟩,
    ⟨.simd64, .reg ⟨3⟩, .stack ⟨0⟩⟩,
    ⟨.simd64, .reg ⟨2⟩, .stack ⟨0⟩⟩], by decide⟩

private def pending := initializePending (compose [sharedSlot])

example : pending.map (·.ready) = [false, true, true] := rfl
example : (select pending (by intro h; cases h)).val = 1 := rfl

private theorem valid : ValidPending scratch pending :=
  initializePending_valid scratch _
    (compose_refines [sharedSlot] ((inferTypes_isSome_iff _).mp rfl)).consistent

example : ReadersAgree scratch pending := by
  obtain ⟨_, reads⟩ := valid.readable
  exact reads.readersAgree

-- Sharing storage is allowed across a boundary, but simultaneous readers
-- cannot demand different widths of the same incoming register.
private def conflicting : List (PendingAssignment target) :=
  [⟨.gpr32Raw, .reg ⟨1⟩, .program (.reg ⟨0⟩), true⟩,
   ⟨.gpr64Raw, .reg ⟨2⟩, .program (.reg ⟨0⟩), true⟩]

example : ¬ ValidPending scratch conflicting := by
  intro h
  obtain ⟨_, reads⟩ := h.readable
  have bad : AllocationType.gpr32Raw = .gpr64Raw :=
    reads.readersAgree conflicting[0] (by simp [conflicting])
      conflicting[1] (by simp [conflicting]) rfl
  contradiction

-- The narrow and wide accesses alias by register number. Neither write is ready.
private def mixedCycle : ParallelTransfer target :=
  ⟨[⟨.gpr32Raw, .reg ⟨1⟩, .reg ⟨2⟩⟩, ⟨.gpr64Raw, .reg ⟨2⟩, .reg ⟨1⟩⟩], by decide⟩

private def cyclePending := initializePending (compose [mixedCycle])

example : cyclePending.map (·.ready) = [false, false] := rfl
example : (select cyclePending (by intro h; cases h)).val = 0 := rfl

-- Stores from saved registers have the same priority as other register stores.
private def ready : List (PendingAssignment target) :=
  [⟨.simd128, .stack ⟨0⟩, .program (.stack ⟨16⟩), true⟩,
   ⟨.gpr32Raw, .stack ⟨32⟩, .saved, true⟩,
   ⟨.gpr64Raw, .stack ⟨40⟩, .program (.reg ⟨1⟩), true⟩,
   ⟨.simd64, .reg ⟨0⟩, .program (.reg ⟨1⟩), true⟩]

example : ready.map (·.priority) = [3, 2, 2, 1] := rfl
example : (select ready (by intro h; cases h)).val = 3 := rfl
example : (select (ready.take 3) (by intro h; cases h)).val = 1 := rfl

end CloverJIT.PendingExamples
