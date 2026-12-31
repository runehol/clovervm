import CloverJIT.AllocationDifferential.Cost

namespace CloverJIT.AllocationDifferential.Examples

open Allocation MaterializerDifferential

private def cfg : Config where
  registers := fun _ => ⟨[0, 1], 16, 17⟩
  fixedCells := [⟨⟨.incomingParameter, -8⟩, 8⟩, ⟨⟨.incomingParameter, -16⟩, 8⟩]

private abbrev Loc := ProgramLocation target .gpr64Raw
private def slot (n : Nat) : Loc := .stack ⟨n, ⟨.incomingParameter, -8 * (n + 1 : Int)⟩⟩

-- A stack copy uses a scratch register and costs a load plus a store.
private def stackCopy : ParallelTransfer target :=
  ⟨[⟨.gpr64Raw, slot 1, slot 0⟩], by decide⟩

#guard Id.run do
  let c := CostCounts.addSequence {} 1 [stackCopy]
  return c == ⟨0, 1, 1, 0, 0⟩ && c.cost == 8 && c.cost { load := 2, store := 3 } == 5

private def defAt (id pos : Nat) (loc : Loc) : Occurrence target .gpr64Raw :=
  ⟨pos, .defn, .result ⟨id⟩, .fixedLocation loc⟩

private def arg (edge index : Nat) : Occurrence target .gpr64Raw :=
  ⟨4, .use, .edgeArgument ⟨edge⟩ index, .anyLocation .none⟩

private def edge (e i dst : Nat) : Connection :=
  .blockEdge ⟨e⟩ i ⟨dst⟩

-- Arm 0 swaps registers at frequency min(10, 1). Arm 1 stores at
-- min(10, 100). Its other argument already occupies the right register.
private def arms : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 10⟩, ⟨6, 1⟩, ⟨8, 100⟩]
  scan := ⟨[⟨.gpr64Raw, [defAt 0 1 (.reg 0), arg 0 0, arg 1 0]⟩,
            ⟨.gpr64Raw, [defAt 1 1 (.reg 1), arg 0 1, arg 1 1]⟩,
            ⟨.gpr64Raw, [defAt 2 7 (.reg 1)]⟩, ⟨.gpr64Raw, [defAt 3 7 (.reg 0)]⟩,
            ⟨.gpr64Raw, [defAt 4 9 (slot 0)]⟩, ⟨.gpr64Raw, [defAt 5 9 (.reg 1)]⟩],
           [edge 0 0 2, edge 0 1 3, edge 1 0 4, edge 1 1 5]⟩
  wellFormed := by decide

private def referenceCounts (p : Problem) (requests : List MergeRequest := []) : Option CostCounts := do
  let packed := pack_correct _ _ p.wellFormed requests
  let laws := targetLaws p.valid
  let strategy := Strategy.reference laws packed.valid p.weight
  let r := strategy.run laws
  if done : r.assignment.Complete then
    if supported : EightByteSpills r.assignment then
      return costCounts p packed r.assignment (strategy.run_correct laws).valid done supported
  none

#guard arms.feasible
#guard (referenceCounts arms).any fun c => c == ⟨3, 0, 10, 0, 0⟩ && c.cost == 43

-- The forced reload runs at the split frequency, not the definition's.
private def reload : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 1⟩, ⟨2, 10⟩]
  scan := ⟨[⟨.gpr64Raw, [defAt 0 1 (slot 0),
    ⟨2, .use, .operand ⟨1⟩ 0, .fixedLocation (.reg 0)⟩]⟩], []⟩
  wellFormed := by decide

#guard Id.run do
  let packed := pack_correct _ _ reload.wellFormed []
  let score := allocationScore reload packed (by decide)
  let r := search (targetLaws reload.valid) packed.valid reload.weight score 5
  return !r.limitReached && r.completed == 1 && r.best.any (fun best => best.score == 40)

-- Both 2 and 4 are legal. The search visits 2 first but should keep
-- the cheaper reload at 4 when the frequency drops.
private def cooling : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 10⟩, ⟨4, 1⟩]
  scan := ⟨[⟨.gpr64Raw, [defAt 0 1 (slot 0),
    ⟨4, .use, .operand ⟨1⟩ 0, .fixedLocation (.reg 0)⟩]⟩], []⟩
  wellFormed := by decide

#guard Id.run do
  let packed := pack_correct _ _ cooling.wellFormed []
  let score := allocationScore cooling packed (by decide)
  let r := search (targetLaws cooling.valid) packed.valid cooling.weight score 100
  let some best := r.best | return false
  let first :: _ := best.trace | return false
  let .split c := first.action | return false
  return !r.limitReached && r.completed > 1 && best.score == 4 && c == ⟨1, some 4⟩

-- The input and result pack together. Incompatible requirements force
-- them apart, leaving a hot emitter fixup and no materialized copy.
private def destructive : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 1⟩, ⟨2, 10⟩]
  scan := ⟨[⟨.gpr64Raw, [defAt 0 1 (.reg 1),
              ⟨2, .use, .operand ⟨1⟩ 0, .fixedLocation (.reg 1)⟩]⟩,
            ⟨.gpr64Raw, [defAt 1 3 (.reg 0)]⟩],
           [.sameAsInput ⟨1⟩ 0]⟩
  wellFormed := by decide

#guard (pack destructive.scan destructive.requests).size == 1
#guard destructive.feasible
#guard (referenceCounts destructive destructive.requests).any fun c =>
  c == ⟨0, 0, 0, 10, 0⟩ && c.cost == 10 && c.cost { fixup := 2 } == 20

private def reuse : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 1⟩]
  scan := ⟨[⟨.gpr64Raw, [defAt 0 1 (.reg 1),
              ⟨2, .use, .operand ⟨1⟩ 0, .anyRegister⟩]⟩,
            ⟨.gpr64Raw, [⟨3, .defn, .result ⟨1⟩, .anyRegister⟩]⟩],
           [.sameAsInput ⟨1⟩ 0]⟩
  wellFormed := by decide

#guard Id.run do
  let packed := pack_correct _ _ reuse.wellFormed []
  let score := allocationScore reuse packed (by decide)
  let r := search (targetLaws reuse.valid) packed.valid reuse.weight score 100
  let some best := r.best | return false
  let pub := best.assignment.publish (frameLayout cfg) reuse.wellFormed packed best.valid.1 best.complete
  let some dst := pub.occurrences.lookup (.result ⟨1⟩) | return false
  return !r.limitReached && best.score == 0 && dst.snd.storage == .reg .gpr 1

-- Only the two flexible uses benefit from registers. The definition is fixed on the stack.
-- The unmarked recovery argument contributes nothing.
private def marked : Problem where
  config := cfg
  valid := by decide
  frequencies := #[⟨0, 1⟩, ⟨4, 10⟩]
  scan := ⟨[⟨.gpr64Raw, [defAt 0 1 (slot 0),
              ⟨4, .use, .operand ⟨1⟩ 0, .anyLocation .preferRegister⟩,
              ⟨4, .use, .operand ⟨1⟩ 1, .anyLocation .preferRegister⟩,
              ⟨5, .use, .operand ⟨1⟩ 2, .anyLocation .none⟩]⟩], []⟩
  wellFormed := by decide

#guard (referenceCounts marked).any fun c =>
  c == ⟨0, 0, 0, 0, 20⟩ && c.cost == 20 && c.cost { stackOccurrence := 3 } == 60

-- Two simultaneous definitions compete for one register. Spilling the
-- first, unmarked definition leaves the register for the marked one.
private def pressure : Problem where
  config := { cfg with registers := fun _ => ⟨[0], 16, 17⟩ }
  valid := by decide
  frequencies := #[⟨0, 10⟩]
  scan := ⟨[⟨.gpr64Raw, [⟨1, .defn, .result ⟨0⟩, .anyLocation .none⟩]⟩,
            ⟨.gpr64Raw, [⟨1, .defn, .result ⟨1⟩, .anyLocation .preferRegister⟩]⟩], []⟩
  wellFormed := by decide

#guard Id.run do
  let packed := pack_correct _ _ pressure.wellFormed []
  let score := allocationScore pressure packed (by decide)
  -- Equal eviction weights keep the first placement from being displaced.
  let weight : Weight target := fun _ _ => 0
  let first := search (targetLaws pressure.valid) packed.valid weight (fun _ _ _ => 0) 30
  let some baseline := first.best | return false
  let r := search (targetLaws pressure.valid) packed.valid weight score 30
  let some best := r.best | return false
  let pub := best.assignment.publish (frameLayout pressure.config) pressure.wellFormed
    packed best.valid.1 best.complete
  let some dst := pub.occurrences.lookup (.result ⟨1⟩) | return false
  return score baseline.assignment baseline.valid baseline.complete == 10 &&
    !r.limitReached && best.score == 0 && dst.snd.storage == .reg .gpr 0

end CloverJIT.AllocationDifferential.Examples
