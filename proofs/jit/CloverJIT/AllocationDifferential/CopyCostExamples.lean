import CloverJIT.AllocationDifferential.CopyCost

namespace CloverJIT.AllocationDifferential.Examples

open Allocation MaterializerDifferential

private def cfg : Config where
  registers := fun _ => ⟨[0, 1], 16, 17⟩
  fixedCells := [⟨-8, 8⟩, ⟨-16, 8⟩]

private abbrev Loc := ProgramLocation target .gpr64
private def slot (n : Nat) : Loc := .stack ⟨n, -8 * (n + 1 : Int)⟩

-- A stack copy uses a scratch register and costs a load plus a store.
private def stackCopy : ParallelTransfer target :=
  ⟨[⟨.gpr64, slot 1, slot 0⟩], by decide⟩

#guard Id.run do
  let c := CopyCounts.addSequence {} 1 [stackCopy]
  return c == ⟨0, 1, 1⟩ && c.cost == 8 && c.cost { load := 2, store := 3 } == 5

private def defAt (id pos : Nat) (loc : Loc) : Occurrence target .gpr64 :=
  ⟨pos, .defn, .result ⟨id⟩, .fixedLocation loc, false⟩

private def arg (edge index : Nat) (r : Fin 64) : Occurrence target .gpr64 :=
  ⟨4, .use, .edgeArgument ⟨edge⟩ index, .fixedLocation (.reg r), false⟩

private def edge (e i dst : Nat) : Connection :=
  .blockEdge ⟨e⟩ (.edgeArgument ⟨e⟩ i) (.result ⟨dst⟩)

-- Arm 0 swaps registers at frequency min(10, 1). Arm 1 stores at
-- min(10, 100). Its other argument already occupies the right register.
private def arms : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 10⟩, ⟨6, 1⟩, ⟨8, 100⟩]
  scan := ⟨[⟨.gpr64, [defAt 0 1 (.reg 0), arg 0 0 0, arg 1 0 0]⟩,
            ⟨.gpr64, [defAt 1 1 (.reg 1), arg 0 1 1, arg 1 1 1]⟩,
            ⟨.gpr64, [defAt 2 7 (.reg 1)]⟩, ⟨.gpr64, [defAt 3 7 (.reg 0)]⟩,
            ⟨.gpr64, [defAt 4 9 (slot 0)]⟩, ⟨.gpr64, [defAt 5 9 (.reg 1)]⟩],
           [edge 0 0 2, edge 0 1 3, edge 1 0 4, edge 1 1 5]⟩
  wellFormed := by decide

#guard Id.run do
  let packed := pack_correct _ _ arms.wellFormed []
  let laws := targetLaws arms.valid
  let strategy := Strategy.reference laws packed.valid arms.weight
  let r := strategy.run laws
  if done : r.assignment.Complete then
    if supported : EightByteSpills r.assignment then
      let c := copyCounts arms packed r.assignment (strategy.run_correct laws).valid done supported
      return c == ⟨3, 0, 10⟩ && c.cost == 43
  return false

-- The forced reload runs at the split frequency, not the definition's.
private def reload : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 1⟩, ⟨2, 10⟩]
  scan := ⟨[⟨.gpr64, [defAt 0 1 (slot 0),
    ⟨2, .use, .operand ⟨1⟩ 0, .fixedLocation (.reg 0), false⟩]⟩], []⟩
  wellFormed := by decide

#guard Id.run do
  let packed := pack_correct _ _ reload.wellFormed []
  let score := copyScore reload packed (by decide)
  let r := search (targetLaws reload.valid) packed.valid reload.weight score 5
  return !r.limitReached && r.completed == 1 && r.best.any (fun best => best.score == 40)

-- Both 2 and 4 are legal. The search visits 2 first but should keep
-- the cheaper reload at 4 when the frequency drops.
private def cooling : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 10⟩, ⟨4, 1⟩]
  scan := ⟨[⟨.gpr64, [defAt 0 1 (slot 0),
    ⟨4, .use, .operand ⟨1⟩ 0, .fixedLocation (.reg 0), false⟩]⟩], []⟩
  wellFormed := by decide

#guard Id.run do
  let packed := pack_correct _ _ cooling.wellFormed []
  let score := copyScore cooling packed (by decide)
  let r := search (targetLaws cooling.valid) packed.valid cooling.weight score 100
  let some best := r.best | return false
  let first :: _ := best.trace | return false
  let .split c := first.action | return false
  return !r.limitReached && r.completed > 1 && best.score == 4 && c == ⟨1, some 4⟩

end CloverJIT.AllocationDifferential.Examples
