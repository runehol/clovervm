import CloverJIT.Verification

namespace CloverJIT

variable {T : Target}

/-- Only incoming values that supply a changed program destination are required.
    The schedule summary contains program keys only. Multiple keys may share a source. -/
def requiredInputs (input : SparseState T) : Typing T :=
  fun loc =>
    if input.origins.entries.any (fun entry => entry.2 == loc) then input.requirements loc
    else none

/-- Count writes before any cancellation in the origin map. A separate pass
    lets the joint checker reuse the ordinary read checker unchanged. -/
def programWriteCount (output : Trace T) : Nat :=
  output.foldl (fun count phase =>
    phase.assignments.foldl (fun n a =>
      match a.dst with
      | .program _ => n + 1
      | .scratch _ => n) count) 0

/-- Each changed input key needs at least one write to reach its origin.
    Matching all those keys exhausts the budget, ruling out extra writes. -/
def verifyJoint (scratch : Scratch T) (s : Sequence T) (cs : Copies T) : Bool :=
  match SparseState.summarize (ofSchedule s) with
  | none => false
  | some input =>
    let output := ofCopies scratch cs
    match checkReads (requiredInputs input) output with
    | none => false
    | some origins =>
      input.origins.agreesOnProgram origins &&
        programWriteCount output == input.origins.entries.length

end CloverJIT
