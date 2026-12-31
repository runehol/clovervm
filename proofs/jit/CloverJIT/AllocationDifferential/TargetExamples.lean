import CloverJIT.AllocationDifferential.Target

namespace CloverJIT.AllocationDifferential.Examples

open Allocation MaterializerDifferential

private def config : Config where
  registers
    | .gpr => ⟨[0, 1], 16, 17⟩
    | .simd => ⟨[16], 30, 31⟩
  fixedCells := [⟨⟨.incomingParameter, -8⟩, 8⟩, ⟨⟨.incomingParameter, 0⟩, 16⟩]

example : config.Valid := by decide
example : TargetLaws (machine config) (scratch config) := targetLaws (by decide)

-- Reject a duplicate candidate, a reserved candidate and a shared scratch pair.
example : ¬ ClassConfig.Valid ⟨[0, 0], 16, 17⟩ := by decide
example : ¬ ClassConfig.Valid ⟨[17], 16, 17⟩ := by decide
example : ¬ ClassConfig.Valid ⟨[], 16, 16⟩ := by decide

-- Cell compatibility concerns only fixed requirements, even when lifetimes do not overlap.
private def cells (offset : Int) : Config :=
  { config with fixedCells := [⟨⟨.incomingParameter, 0⟩, 16⟩, ⟨⟨.incomingParameter, offset⟩, 8⟩] }

private def fixedScan (offset : Int) : LiveRangeScan target :=
  ⟨[⟨.simd128, [⟨1, .defn, .result ⟨0⟩, .fixedLocation (.stack ⟨0, ⟨.incomingParameter, 0⟩⟩)⟩]⟩,
    ⟨.gpr64Raw, [⟨3, .defn, .result ⟨1⟩, .fixedLocation (.stack ⟨1, ⟨.incomingParameter, offset⟩⟩)⟩]⟩], []⟩

example : (cells 8).Valid := by decide
example : ¬ WellFormed (machine (cells 8)) (fixedScan 8) := by decide
example : ¬ WellFormed (machine (cells 0)) (fixedScan 0) := by decide
example : WellFormed (machine (cells 16)) (fixedScan 16) := by decide

-- Same displacement, separate areas. A spill cannot be fixed even when listed.
#guard !partialOverlap (.stack ⟨.incomingParameter, 32⟩ 16)
  (.stack ⟨.outgoingCallArgument, 32⟩ 8)
#guard Storage.stack ⟨.incomingParameter, 32⟩ 8 != .stack ⟨.outgoingCallArgument, 32⟩ 8
#guard !(machine { config with fixedCells := [⟨⟨.spillSlot, -8⟩, 8⟩] }).validFixed
  (ty := .gpr64Raw) (.stack ⟨0, ⟨.spillSlot, -8⟩⟩)

-- A call consumes its outgoing argument Early and reserves the cell Late.
private def callTarget := machine { config with fixedCells :=
  [⟨⟨.outgoingCallArgument, 32⟩, 8⟩, ⟨⟨.incomingParameter, 32⟩, 8⟩] }

private def stackClobber : Occurrence target .gpr64Tagged :=
  ⟨3, .defn, .clobber ⟨1⟩ 0, .fixedLocation (.stack ⟨0, ⟨.outgoingCallArgument, 32⟩⟩)⟩

private def callScan (pos : Allocation.Position) (arg : StackAccess .gpr64Tagged) : LiveRangeScan target :=
  ⟨[⟨.gpr64Tagged, [⟨1, .defn, .result ⟨0⟩, .anyLocation .none⟩,
       ⟨pos, .use, .operand ⟨1⟩ 0, .fixedLocation (.stack arg)⟩]⟩,
    ⟨.gpr64Tagged, [stackClobber]⟩], []⟩

private def outgoing : StackAccess .gpr64Tagged := ⟨0, ⟨.outgoingCallArgument, 32⟩⟩
private def incoming : StackAccess .gpr64Tagged := ⟨1, ⟨.incomingParameter, 32⟩⟩

example : WellFormed callTarget (callScan 2 outgoing) := by decide
example : Feasible callTarget (callScan 2 outgoing) := by decide
example : ¬ Feasible callTarget (callScan 3 outgoing) := by decide
example : WellFormed callTarget (callScan 3 incoming) := by decide
example : Feasible callTarget (callScan 3 incoming) := by decide
example : ¬ WellFormedRange callTarget
    ⟨.gpr64Tagged, [{ stackClobber with position := 2 }]⟩ := by decide
example : ¬ WellFormedRange callTarget
    ⟨.gpr64Tagged, [stackClobber, ⟨4, .use, .operand ⟨2⟩ 0, .anyRegister⟩]⟩ := by decide

-- The same number can be available in a different class. An ABI fixed
-- register may also lie outside the ordinary allocation pool.
#guard !(machine config).validFixed (ty := .gpr64Tagged) (.reg 16)
#guard !(machine config).validFixed (ty := .gpr32Raw) (.reg 17)
#guard (machine config).validFixed (ty := .simd128) (.reg 16)
#guard (machine config).validFixed (ty := .gpr64Raw) (.reg 2)

-- A slot can change register class while retaining its whole extent.
#guard (machine config).validFixed (ty := .gpr64Raw) (.stack ⟨0, ⟨.incomingParameter, -8⟩⟩)
#guard (machine config).validFixed (ty := .simd64) (.stack ⟨0, ⟨.incomingParameter, -8⟩⟩)
#guard !(machine config).validFixed (ty := .gpr32Raw) (.stack ⟨0, ⟨.incomingParameter, -8⟩⟩)
#guard !(machine config).validFixed (ty := .gpr64Raw) (.stack ⟨0, ⟨.incomingParameter, 0⟩⟩)

private def bridge : Slice target .gpr64Tagged := ⟨0, 0, some 2, none⟩
#guard bridge.accepts (machine config) [] (.physical (.reg 0))
#guard !bridge.accepts (machine config) [] (.physical (.reg 16))

end CloverJIT.AllocationDifferential.Examples
