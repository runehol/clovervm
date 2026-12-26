import CloverJIT.Allocation.LegalCuts
import CloverJIT.Allocation.SplittabilityProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def part (i j : Nat) (p : Option Position := none) : Slice target .gpr64Raw :=
  ⟨i, j, p, none⟩

-- The second occurrence determines whether the fallback needs a transfer.
#guard (part 0 2).findCut [param, result] none == some ⟨1, none⟩
#guard (part 0 2).findCut [param, input] none == some ⟨1, some 2⟩
#guard (part 1 3 (some 2)).findCut [param, input, repeated] none == some ⟨2, some 2⟩

-- The next even point must still be strictly inside an empty bridge.
private def gap := [param, argument 0]
#guard (part 1 1 (some 2)).findCut gap (some 6) == some ⟨1, some 4⟩
#guard !(part 1 1 (some 2)).splittable gap (some 4)

-- A definition cannot supply a transfer until Next.
#guard (part 0 1).findCut gap (some 4) == some ⟨1, some 2⟩
#guard !(part 0 1).splittable gap (some 2)
#guard !(part 0 1).splittable [temp] none
#guard !(part 0 1).splittable [clobber] none

-- At a use, prefer trimming the left end when both cuts are possible.
#guard (part 1 2 (some 2)).findCut gap none == some ⟨1, some 6⟩
#guard (part 1 2 (some 2)).findCut [param, { input with position := 4 }, argument 0]
  (some 6) == some ⟨1, some 4⟩
#guard !(part 1 2 (some 6)).splittable gap none

-- A Late use already covers exactly [2,4). Reusing the incoming point
-- separates the read from the value carried onward through the instruction.
private abbrev lateBundle : Bundle target := ⟨.gpr64Raw, [param, recovery, argument 0]⟩
private def readSlice := part 1 2 (some 2)
private def lateState : Assignment #[lateBundle] where
  slices i := by
    have eq : i = ⟨0, by decide⟩ := Subsingleton.elim (α := Fin 1) i 0
    subst i
    exact [part 0 1, readSlice, part 2 3 (some 4)]

example : lateState.Valid machine := by decide
#guard readSlice.coverage lateBundle.occurrences (some 4) == [recovery.minimumCoverage]
#guard readSlice.findCut lateBundle.occurrences (some 4) == some ⟨2, some 2⟩
#guard !(readSlice.splittable lateBundle.occurrences none)

private def afterCut := do
  let c ← readSlice.findCut lateBundle.occurrences (some 4)
  lateState.split ⟨0, by decide⟩ 1 c

#guard afterCut.any fun s =>
  decide (s.Valid machine) &&
    ((Slice.withOutgoing (s.slices ⟨0, by decide⟩)).map fun (x, out) =>
      x.coverage lateBundle.occurrences out) == [[⟨1, 2⟩], [⟨2, 4⟩], [⟨2, 4⟩], [⟨4, 7⟩]]

-- Assignment does not affect the structural answer. The operation itself
-- requires the strategy to select an unassigned slice.
private def placed : Slice target .gpr64Raw := ⟨1, 2, some 2, some (.physical (.reg ⟨0⟩))⟩
#guard placed.splittable lateBundle.occurrences (some 4)
example : ¬ placed.LegalCut lateBundle.occurrences (some 4) ⟨2, some 2⟩ := by decide

-- Enumerate by occurrence index, then transfer position. Different cuts
-- can share either coordinate, but never both.
#guard (part 0 3).legalCuts [param, input, repeated] none ==
  [⟨1, some 2⟩, ⟨2, some 2⟩]
#guard (part 0 2).legalCuts gap none == [⟨1, some 2⟩, ⟨1, some 4⟩, ⟨1, some 6⟩]
#guard (part 0 2).legalCuts [param, result] none == [⟨1, none⟩]

-- Outer cuts exclude their adjacent endpoint. An empty slice has both
-- bounds at one index, while a single use can be trimmed on either side.
#guard (part 1 1 (some 2)).legalCuts gap (some 6) == [⟨1, some 4⟩]
#guard (part 1 1 (some 2)).legalCuts gap (some 4) == []
#guard (part 1 2 (some 2)).legalCuts [param, { input with position := 4 }, argument 0]
  (some 6) == [⟨1, some 4⟩, ⟨2, some 4⟩]
#guard readSlice.legalCuts lateBundle.occurrences (some 4) == [⟨2, some 2⟩]
#guard placed.legalCuts lateBundle.occurrences (some 4) == []

end CloverJIT.Allocation.Examples
