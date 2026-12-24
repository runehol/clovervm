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
example : ¬ Config.Valid { config with fixedCells := [⟨0, 16⟩, ⟨8, 8⟩] } := by decide

-- The same number can be available in a different class. An ABI fixed
-- register may also lie outside the ordinary allocation pool.
#guard !(machine config).validFixed (ty := .taggedGpr64) (.reg 16)
#guard !(machine config).validFixed (ty := .gpr32) (.reg 17)
#guard (machine config).validFixed (ty := .simd128) (.reg 16)
#guard (machine config).validFixed (ty := .gpr64) (.reg 2)

-- A slot can change register class while retaining its whole extent.
#guard (machine config).validFixed (ty := .gpr64) (.stack ⟨0, -8⟩)
#guard (machine config).validFixed (ty := .simd64) (.stack ⟨0, -8⟩)
#guard !(machine config).validFixed (ty := .gpr32) (.stack ⟨0, -8⟩)
#guard !(machine config).validFixed (ty := .gpr64) (.stack ⟨0, 0⟩)

private def bridge : Slice target .taggedGpr64 := ⟨0, 0, some 2, none⟩
#guard bridge.accepts (machine config) [] (.physical (.reg 0))
#guard !bridge.accepts (machine config) [] (.physical (.reg 16))

end CloverJIT.AllocationDifferential.Examples
