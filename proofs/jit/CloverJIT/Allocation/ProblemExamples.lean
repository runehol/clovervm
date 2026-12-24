import CloverJIT.Allocation.ProblemProofs
import CloverJIT.TransferExamples

namespace CloverJIT.Allocation.Examples

open AArch64 TransferExamples

/-- Each class uses the selected subset of the four permitted registers. -/
def machineWith (regs : List (Fin 8)) : AllocationTarget target where
  RegisterClass := RegisterClass
  classEq := inferInstance
  registerClass := AllocationType.registerClass
  Register := fun _ => Fin 8
  registers := fun _ => regs
  access := fun _ r => ⟨r⟩
  slotSize := AllocationType.width
  stackOffset := fun access => access.byteOffset
  validFixed := fun {ty} loc => match loc with
    | .reg r => r.index < 4
    -- The example ABI shares eight-byte cells across classes. Each
    -- permitted offset has one size, independently of spill layout.
    | .stack s => decide (
        (ty.width = 8 ∧ (s.byteOffset = 0 ∨ s.byteOffset = 16)) ∨
        (ty.width = 4 ∧ s.byteOffset = 8) ∨
        (ty.width = 16 ∧ s.byteOffset = 32))
  interferes := TransferExamples.interferes
  interferenceDecidable := by
    intro x y
    cases x with
    | scratch => cases y with
      | scratch => simp only [interferes]; infer_instance
      | program p => cases p <;> simp only [interferes] <;> infer_instance
    | program p =>
      cases y with
      | scratch => cases p <;> simp only [interferes] <;> infer_instance
      | program q => cases p <;> cases q <;> simp only [interferes] <;> infer_instance

def machine := machineWith [0, 1, 2, 3]

abbrev Occ := Occurrence target .gpr64
def param : Occ := ⟨1, .defn, .result ⟨0⟩, .anyLocation, false⟩
def input : Occ := ⟨2, .use, .operand ⟨1⟩ 0, .anyRegister, true⟩
def repeated : Occ := { input with anchor := .operand ⟨1⟩ 1 }
def recovery : Occ := ⟨3, .use, .operand ⟨1⟩ 2, .anyLocation, false⟩
def clobber : Occ := ⟨3, .defn, .clobber ⟨1⟩ 0, .fixedLocation (.reg ⟨0⟩), false⟩
def temp : Occ := ⟨2, .defn, .temporary ⟨1⟩ 0, .anyRegister, true⟩
def range (os : List Occ) : LiveRange target := ⟨.gpr64, os⟩

example : WellFormedRange machine (range [clobber]) := by decide
example : (range [clobber]).coverage = some ⟨3, 4⟩ := by decide
example : WellFormedRange machine (range [temp]) := by decide
example : WellFormedRange machine (range [param, input, repeated, recovery]) := by decide
example : (range [param, input, repeated, recovery]).coverage = some ⟨1, 4⟩ := by decide
example : ¬ WellFormedRange machine (range []) := by decide
example : ¬ WellFormedRange machine (range [input]) := by decide
example : ¬ WellFormedRange machine (range [param, clobber]) := by decide
example : ¬ WellFormedRange machine (range [param, { input with position := 1 }]) := by decide
example : ¬ WellFormedRange machine (range [param, recovery, input]) := by decide
example : ¬ WellFormedRange machine (range [temp, { input with position := 4 }]) := by decide
example : ¬ WellFormedRange machine (range [clobber, { input with position := 4 }]) := by decide
example : ¬ WellFormedRange machine
    (range [{ clobber with requirement := .fixedLocation (.reg ⟨6⟩) }]) := by decide

-- Both arms pass the same value back to the same parameter.
def argument (e : Nat) (i : Nat := 0) : Occ :=
  ⟨6, .use, .edgeArgument ⟨e⟩ i, .anyLocation, false⟩

def edge (e : Nat) (i : Nat := 0) : Connection :=
  .blockEdge ⟨e⟩ (argument e i).anchor param.anchor

def loopScan : LiveRangeScan target :=
  ⟨[range [param, input, repeated, recovery, argument 0, argument 1]], [edge 0, edge 1]⟩

example : WellFormed machine loopScan := by decide
example : ¬ WellFormed machine { loopScan with connections := [edge 2] } := by decide
example : ¬ WellFormed machine ⟨[range [param], range [param]], []⟩ := by decide
example : ¬ WellFormed machine
    ⟨[range [param, argument 0, argument 0 1]], [edge 0, edge 0 1]⟩ := by decide

-- Distinct parameters on one arm must agree on their entry position.
def twoBindings (entry : Position) : LiveRangeScan target :=
  let second := { param with anchor := .result ⟨3⟩, position := entry }
  ⟨[range [param, argument 0, argument 0 1], range [second]],
    [edge 0, .blockEdge ⟨0⟩ (argument 0 1).anchor second.anchor]⟩

example : WellFormed machine (twoBindings 1) := by decide
example : ¬ WellFormed machine (twoBindings 9) := by decide

def other : Occurrence target .simd64 := ⟨9, .defn, .result ⟨2⟩, .anyLocation, false⟩
example : ¬ WellFormed machine
    ⟨[range [param, argument 0], ⟨.simd64, [other]⟩],
      [.blockEdge ⟨0⟩ (argument 0).anchor other.anchor]⟩ := by decide

-- The reused input stays live. Packing can decline this valid connection.
def result : Occ := ⟨3, .defn, .result ⟨1⟩, .anyRegister, true⟩
def destructive : LiveRangeScan target :=
  ⟨[range [param, input, argument 0], range [result]],
    [.sameAsInput input.anchor result.anchor]⟩
example : WellFormed machine destructive := by decide
example : ¬ WellFormed machine
    { destructive with connections := [.sameAsInput input.anchor param.anchor] } := by decide

end CloverJIT.Allocation.Examples
