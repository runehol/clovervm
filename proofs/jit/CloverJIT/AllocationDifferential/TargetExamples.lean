import CloverJIT.AllocationDifferential.Target

namespace CloverJIT.AllocationDifferential.Examples

open Allocation MaterializerDifferential

private def config : Config where
  registers
    | .gpr => ⟨[0, 1], 16, 17⟩
    | .simd => ⟨[16], 30, 31⟩
  fixedCells := [⟨-8, 8⟩, ⟨0, 16⟩]

example : config.Valid := by decide
example : TargetLaws (machine config) (scratch config) := targetLaws (by decide)

-- Reject a duplicate candidate, a reserved candidate and a shared scratch pair.
example : ¬ ClassConfig.Valid ⟨[0, 0], 16, 17⟩ := by decide
example : ¬ ClassConfig.Valid ⟨[17], 16, 17⟩ := by decide
example : ¬ ClassConfig.Valid ⟨[], 16, 16⟩ := by decide

-- Cell compatibility concerns only fixed requirements, even when lifetimes do not overlap.
private def cells (offset : Int) : Config :=
  { config with fixedCells := [⟨0, 16⟩, ⟨offset, 8⟩] }

private def fixedScan (offset : Int) : LiveRangeScan target :=
  ⟨[⟨.simd128, [⟨1, .defn, .result ⟨0⟩, .fixedLocation (.stack ⟨0, 0⟩), false⟩]⟩,
    ⟨.gpr64Raw, [⟨3, .defn, .result ⟨1⟩, .fixedLocation (.stack ⟨1, offset⟩), false⟩]⟩], []⟩

example : (cells 8).Valid := by decide
example : ¬ WellFormed (machine (cells 8)) (fixedScan 8) := by decide
example : ¬ WellFormed (machine (cells 0)) (fixedScan 0) := by decide
example : WellFormed (machine (cells 16)) (fixedScan 16) := by decide

-- The same number can be available in a different class. An ABI fixed
-- register may also lie outside the ordinary allocation pool.
#guard !(machine config).validFixed (ty := .gpr64Tagged) (.reg 16)
#guard !(machine config).validFixed (ty := .gpr32Raw) (.reg 17)
#guard (machine config).validFixed (ty := .simd128) (.reg 16)
#guard (machine config).validFixed (ty := .gpr64Raw) (.reg 2)

-- A slot can change register class while retaining its whole extent.
#guard (machine config).validFixed (ty := .gpr64Raw) (.stack ⟨0, -8⟩)
#guard (machine config).validFixed (ty := .simd64) (.stack ⟨0, -8⟩)
#guard !(machine config).validFixed (ty := .gpr32Raw) (.stack ⟨0, -8⟩)
#guard !(machine config).validFixed (ty := .gpr64Raw) (.stack ⟨0, 0⟩)

private def bridge : Slice target .gpr64Tagged := ⟨0, 0, some 2, none⟩
#guard bridge.accepts (machine config) [] (.physical (.reg 0))
#guard !bridge.accepts (machine config) [] (.physical (.reg 16))

end CloverJIT.AllocationDifferential.Examples
