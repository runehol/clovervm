import CloverJIT.Allocation.Successors
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def weight : Weight target := fun _ _ => 0

-- Four registers, one fresh spill and three cuts for the first slice.
-- The second bundle contributes one fixed placement.
private abbrev mixed : Array (Bundle target) :=
  #[⟨.gpr64Raw, [param, argument 0]⟩, ⟨.gpr64Raw, [clobber]⟩]

#guard Id.run do
  let s := Assignment.initial mixed
  let steps := s.successors machine weight
  let cuts := steps.filterMap fun ⟨_, step⟩ => match step.action with
    | .split c => some c
    | .place _ => none
  return steps.map (·.1.bundle.val) == [0, 0, 0, 0, 0, 0, 0, 0, 1] &&
    cuts == [⟨1, some 2⟩, ⟨1, some 4⟩, ⟨1, some 6⟩] &&
    steps.all fun ⟨_, step⟩ => decide (step.successor.Valid machine) &&
      (step.record.replay s machine weight).isSome

-- After a split, the two children share a bundle but have distinct IDs.
-- Placing the first child removes only that child from the pending list.
#guard Id.run do
  let some s := (Assignment.initial mixed).split 0 0 ⟨1, some 4⟩ | return false
  let ids := fun (t : Assignment mixed) =>
    (t.successors machine weight).map (·.1) |>.eraseDups
  let some t := s.place machine weight 0 0 (.physical (.reg ⟨1⟩)) | return false
  return ids s == [⟨0, 0⟩, ⟨0, 1⟩, ⟨1, 0⟩] && ids t == [⟨0, 1⟩, ⟨1, 0⟩]

-- With no registers the temporary is blocked. Still explore the later
-- bundle's fresh spill, then distinguish the dead end from completion.
private abbrev blocked : Array (Bundle target) :=
  #[⟨.gpr64Raw, [temp]⟩, ⟨.gpr64Raw, [param]⟩]

#guard Id.run do
  let a := machineWith []
  let [⟨sl, step⟩] := (Assignment.initial blocked).successors a weight | return false
  return sl.bundle.val == 1 && decide step.successor.Unfinished &&
    (step.successor.successors a weight).isEmpty

#guard Id.run do
  let s := Assignment.initial (T := target) #[⟨.gpr64Raw, [clobber]⟩]
  let [⟨_, step⟩] := s.successors machine weight | return false
  return decide step.successor.Complete && (step.successor.successors machine weight).isEmpty

end CloverJIT.Allocation.Examples
