import CloverJIT.Substitution
import CloverJIT.TransferExamples

namespace CloverJIT.SubstitutionExamples

open TransferExamples

-- A reused load redirects the other reader before testing the slot's writer.
private def load1 : PendingAssignment target :=
  ⟨.gpr64Raw, .reg ⟨1⟩, .program (.stack ⟨0⟩), true⟩
private def load2 : PendingAssignment target :=
  ⟨.gpr64Raw, .reg ⟨2⟩, .program (.stack ⟨0⟩), true⟩
private def store : PendingAssignment target :=
  ⟨.simd64, .stack ⟨0⟩, .program (.reg ⟨3⟩), false⟩
private def reuse : Substitution target .gpr64Raw := .reuseLoad ⟨0⟩ ⟨1⟩

example : remaining load1 [load2, store] (some reuse) =
    [⟨.gpr64Raw, .reg ⟨2⟩, .program (.reg ⟨1⟩), true⟩, { store with ready := true }] := rfl

-- Without reuse, the slot stays blocked until the last reader is removed.
private def noSub : Option (Substitution target .gpr64Raw) := none

example : remaining load1 [load2, store] noSub = [load2, store] := rfl
example : remaining load2 [store] noSub = [{ store with ready := true }] := rfl

-- x1 is overwritten at 64 bits, but its reader needs the old w1.
private def wide : PendingAssignment target :=
  ⟨.gpr64Raw, .reg ⟨1⟩, .program (.reg ⟨2⟩), false⟩
private def narrow : PendingAssignment target :=
  ⟨.gpr32Raw, .reg ⟨2⟩, .program (.reg ⟨1⟩), false⟩
private def save : Substitution target .gpr32Raw := .save (.reg ⟨1⟩)

example : remaining wide [narrow] (some save) =
    [⟨.gpr32Raw, .reg ⟨2⟩, .saved, true⟩] := rfl

-- Sharing a register number does not permit substituting a wide save.
example : narrow.redirect (.save (.reg ⟨1⟩) : Substitution target .gpr64Raw) = narrow := rfl

-- Consuming a saved value cannot release a program writer.
example : updateReady [store] (.saved : PendingSource target .simd64) = [store] := rfl

end CloverJIT.SubstitutionExamples
