import CloverJIT.Allocation.FeasibilityProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open AArch64 TransferExamples

theorem machineLaws : TargetLaws machine scratch where
  refl := interferes_refl
  symm := by
    intro x y
    change interferes x y → interferes y x
    cases x with
    | scratch =>
      cases y with
      | scratch => exact Eq.symm
      | program p => cases p <;> simp [interferes]
    | program p =>
      cases y with
      | scratch => cases p <;> simp [interferes]
      | program q =>
        cases p <;> cases q <;> simp [interferes] <;> grind
  distinct := by intro t; cases t <;> decide
  sameClass := by intro t u; cases t <;> cases u <;> decide
  candidateValid := by intro t; cases t <;> decide
  registerAlias := by
    intro t u r s _ _ h
    change AnyStorage.program (T := target) (Storage.reg t.registerClass r.index) =
      .program (Storage.reg u.registerClass s.index) at h
    simp at h
    exact ⟨h.1, by simp [target, h.1, h.2]⟩
  fixedAlias := by
    intro t u x y hx hy overlap
    change Storage.stack x.byteOffset t.width = .stack y.byteOffset u.width
    simp only [machine, machineWith, target, interferes, decide_eq_true_eq] at hx hy overlap
    congr 1 <;> omega
  registerStack := by
    intro t u r s
    exact fun h => nomatch h
  widthPos := by intro t; cases t <;> decide
  stackStorage_eq := by
    intro t u x y width offset
    change x.byteOffset = y.byteOffset at offset
    change t.width = u.width at width
    change Storage.stack x.byteOffset t.width = .stack y.byteOffset u.width
    rw [offset, width]
  scratchSafe := scratch_safe

def three := machineWith [0, 1, 2]

def fixed (o : Occ) (reg : Fin 8) : Occ :=
  { o with requirement := .fixedLocation (.reg ⟨reg⟩) }

-- x1 and x2 are read Early. x0 receives the result and x1 is clobbered Late.
def call : LiveRangeScan target :=
  ⟨[range [param, fixed input 1, fixed repeated 2], range [fixed result 0],
    range [fixed clobber 1]], []⟩

example : WellFormed three call := by decide
example : Feasible three call := by decide

-- A full temporary cannot switch from x0 to x2 halfway through the call.
def withTemp : LiveRangeScan target := { call with liveRanges := range [temp] :: call.liveRanges }

example : WellFormed three withTemp := by decide
example : CapacityAt three withTemp.fixedDemands withTemp.registerDemands .gpr64 ⟨2, 3⟩ := by decide
example : CapacityAt three withTemp.fixedDemands withTemp.registerDemands .gpr64 ⟨3, 4⟩ := by decide
example : available three withTemp.fixedDemands .gpr64 ⟨2, 4⟩ = [] := by decide
example : ¬ Feasible three withTemp := by decide
example : Feasible machine withTemp := by decide

-- A Late use conflicts with the clobber, even with plenty of other registers.
def lateConflict : LiveRangeScan target :=
  ⟨[range [param, fixed recovery 0], range [clobber]], []⟩

example : WellFormed machine lateConflict := by decide
example : ¬ Feasible machine lateConflict := by decide

def twoFixed : LiveRangeScan target := ⟨[range [param, fixed input 1, fixed repeated 1]], []⟩
example : WellFormed machine twoFixed := by decide
example : ¬ Feasible machine twoFixed := by decide

-- Two operands of one value still count twice. A stack-capable operand is free.
def one := machineWith [0]
example : ¬ Feasible one ⟨[range [param, input, repeated]], []⟩ := by decide
example : Feasible one ⟨[range [param, input, recovery]], []⟩ := by decide

-- Different widths share one class. A SIMD register with the same number is independent.
def narrow : Occurrence target .gpr32 := ⟨1, .defn, .result ⟨7⟩, .anyRegister, true⟩
def wide : Occ := { param with requirement := .anyRegister }
def vector : Occurrence target .simd64 := ⟨1, .defn, .result ⟨8⟩, .anyRegister, true⟩
example : ¬ Feasible one ⟨[range [wide], ⟨.gpr32, [narrow]⟩], []⟩ := by decide
example : Feasible one ⟨[range [wide], ⟨.simd64, [vector]⟩], []⟩ := by decide
example : ¬ Feasible one ⟨[range [fixed param 0], ⟨.gpr32, [narrow]⟩], []⟩ := by decide

-- Tagged and untagged values compete for the same registers and spill cells.
private def rootDef : Occurrence target .taggedGpr64 :=
  ⟨1, .defn, .result ⟨9⟩, .anyRegister, true⟩
example : ¬ Feasible one ⟨[range [wide], ⟨.taggedGpr64, [rootDef]⟩], []⟩ := by decide
example : freshSlot target .taggedGpr64 [] = freshSlot target .gpr64 [] := rfl
example : scratch.saved .taggedGpr64 = scratch.saved .gpr64 := rfl
example : scratch.temporary .taggedGpr64 = scratch.temporary .gpr64 := rfl

-- Edge arguments use the same capacity check as instruction operands.
example : ¬ Feasible one ⟨[range [param, { argument 0 with requirement := .anyRegister },
    { argument 0 1 with requirement := .anyRegister }]], []⟩ := by decide

-- The narrow access is aligned but lies inside the eight-byte cell at 0.
-- Even a later definition cannot make that access a permitted fixed cell.
def stack32 : Occurrence target .gpr32 :=
  { narrow with requirement := .fixedLocation (.stack ⟨4⟩) }
def stack64 : Occ := { param with requirement := .fixedLocation (.stack ⟨0⟩) }
example : ¬ Feasible machine ⟨[range [stack64], ⟨.gpr32, [stack32]⟩], []⟩ := by decide

private def laterCell (offset : Int) : LiveRangeScan target :=
  let d := { narrow with position := 3, requirement := .fixedLocation (.stack ⟨offset⟩) }
  ⟨[range [stack64], ⟨.gpr32, [d]⟩], []⟩

example : Feasible machine (laterCell 4) ∧ ¬ WellFormed machine (laterCell 4) := by decide
example : WellFormed machine (laterCell 8) ∧ Feasible machine (laterCell 8) := by decide

-- Different classes may use the same whole cell at disjoint times.
private def sharedCell (p : Position) : LiveRangeScan target :=
  let d := { vector with position := p, requirement := .fixedLocation (.stack ⟨0⟩) }
  ⟨[range [stack64], ⟨.simd64, [d]⟩], []⟩

example : WellFormed machine (sharedCell 3) ∧ Feasible machine (sharedCell 3) := by decide
example : WellFormed machine (sharedCell 1) ∧ ¬ Feasible machine (sharedCell 1) := by decide

end CloverJIT.Allocation.Examples
