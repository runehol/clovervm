import CloverJIT.AllocationDifferential.AssignmentKey
import CloverJIT.AllocationDifferential.Target
import CloverJIT.Allocation.Place

namespace CloverJIT.AllocationDifferential.Examples

open Allocation MaterializerDifferential

private def config : Config where
  registers := fun _ => ⟨[0, 1], 16, 17⟩
  fixedCells := [⟨⟨.incomingParameter, -8⟩, 8⟩, ⟨⟨.incomingParameter, -8⟩, 8⟩]

private def weight : Weight target := fun _ _ => 0

private def bundleAt (n : Nat) : Bundle target :=
  ⟨.gpr64Raw, [⟨n, .defn, .result ⟨n⟩, .anyLocation .none⟩]⟩

private abbrev pair := #[bundleAt 1, bundleAt 3]

-- The visited set forgets the order of independent placements.
#guard Id.run do
  let start := Assignment.initial pair
  let a := machine config
  let some x := start.place a weight 0 0 (.physical (.reg 0)) | return false
  let some y := start.place a weight 1 0 (.physical (.reg 1)) | return false
  let some xy := x.place a weight 1 0 (.physical (.reg 1)) | return false
  let some yx := y.place a weight 0 0 (.physical (.reg 0)) | return false
  let seen : Std.HashSet (AssignmentKey pair) := ∅
  let seen := seen.insert (assignmentKey xy)
  return seen.contains (assignmentKey yx) && !seen.contains (assignmentKey x)

-- Assigning fresh slots in the opposite order changes the exact assignment.
#guard Id.run do
  let start := Assignment.initial pair
  let a := machine config
  let some x := start.place a weight 0 0 (.spill ⟨8, 0⟩) | return false
  let some y := start.place a weight 1 0 (.spill ⟨8, 0⟩) | return false
  let some xy := x.place a weight 1 0 (.spill ⟨8, 1⟩) | return false
  let some yx := y.place a weight 0 0 (.spill ⟨8, 1⟩) | return false
  return assignmentKey xy != assignmentKey yx

-- Equal storage is insufficient for exact access equality.
private abbrev fixed : Bundle target :=
  ⟨.gpr64Raw, [⟨1, .defn, .result ⟨0⟩, .fixedLocation (.stack ⟨0, ⟨.incomingParameter, -8⟩⟩)⟩]⟩

#guard Id.run do
  let start := Assignment.initial #[fixed]
  let some x := start.place (machine config) weight 0 0 (.physical (.stack ⟨0, ⟨.incomingParameter, -8⟩⟩)) | return false
  let some y := start.place (machine config) weight 0 0 (.physical (.stack ⟨1, ⟨.incomingParameter, -8⟩⟩)) | return false
  return assignmentKey x != assignmentKey y

-- The occurrence partition alone does not determine the transfer point.
private abbrev gap : Bundle target :=
  ⟨.gpr64Raw, [⟨1, .defn, .result ⟨0⟩, .anyLocation .none⟩,
            ⟨4, .use, .operand ⟨1⟩ 0, .anyRegister⟩]⟩

#guard Id.run do
  let start := Assignment.initial #[gap]
  let some x := start.split 0 0 ⟨1, some 2⟩ | return false
  let some y := start.split 0 0 ⟨1, some 4⟩ | return false
  return assignmentKey x != assignmentKey y

end CloverJIT.AllocationDifferential.Examples
