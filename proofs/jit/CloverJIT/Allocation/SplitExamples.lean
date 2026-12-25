import CloverJIT.Allocation.Ownership
import CloverJIT.Allocation.Termination
import CloverJIT.Allocation.SplitProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private abbrev one (os : List Occ) : Array (Bundle target) := #[⟨.gpr64Raw, os⟩]

private def cuts (os : List Occ) (steps : List (Nat × Cut)) :=
  steps.foldlM (m := Option) (fun s step => s.split ⟨0, by simp [one]⟩ step.1 step.2)
    (Assignment.initial (one os))

private def endpoints (os : List Occ) (steps : List (Nat × Cut)) :
    Option (List (Nat × Nat × Option Position × Option Position)) := do
  let s ← cuts os steps
  return (Slice.withOutgoing (s.slices ⟨0, by simp [one]⟩)).map fun (x, out) =>
    (x.beginIdx, x.endIdx, x.incoming, out)

-- A reused input and an independent result separate without a transfer.
#guard endpoints [param, input, result] [(0, ⟨2, none⟩)] ==
  some [(0, 2, none, none), (2, 3, none, none)]
#guard (cuts [param, input, result] [(0, ⟨2, some 2⟩)]).isNone
#guard (cuts [param, input] [(0, ⟨1, none⟩)]).isNone

-- Reuse the incoming point on the right, or the outgoing point on the
-- left. Both orders leave one common source and two destinations.
private def fan := [param, input, repeated]
private def first := (0, Cut.mk 1 (some 2))
private def second := (0, Cut.mk 2 (some 2))
private def incomingFirst := [first, (1, second.2)]
private def outgoingFirst := [second, first]
#guard endpoints fan incomingFirst ==
  some [(0, 1, none, some 2), (1, 2, some 2, none), (2, 3, some 2, none)]
#guard endpoints fan outgoingFirst == endpoints fan incomingFirst

-- Repeated inputs at the same position have distinct owning slices.
#guard (cuts fan incomingFirst).any fun s =>
  decide (s.Owns ⟨0, 1⟩ input.anchor ∧ s.Owns ⟨0, 2⟩ repeated.anchor ∧
    ¬ s.Owns ⟨0, 2⟩ input.anchor ∧ ¬ s.Owns ⟨0, 3⟩ repeated.anchor)

-- Retaining a Late use extends both children through the instruction.
private def recoveries := [param, recovery, { recovery with anchor := .operand ⟨1⟩ 3 }]
#guard ((cuts recoveries [second]).map Assignment.occupants).any List.isEmpty
#guard (cuts recoveries [second]).any fun s =>
  ((Slice.withOutgoing (s.slices ⟨0, by decide⟩)).map fun (x, out) =>
    x.coverage (one recoveries)[0].occurrences out) == [[⟨1, 4⟩], [⟨2, 4⟩]]

-- Cut twice at one index, then split the empty bridge at its interior.
private def gap := [param, argument 0]
private def lastCut := (1, Cut.mk 1 (some 6))
private def bridgeSteps := [first, lastCut]
#guard endpoints gap bridgeSteps ==
  some [(0, 1, none, some 2), (1, 1, some 2, some 6), (1, 2, some 6, none)]
#guard endpoints gap [(0, lastCut.2), first] == endpoints gap bridgeSteps
#guard endpoints gap (bridgeSteps ++ [(1, ⟨1, some 4⟩)]) ==
  some [(0, 1, none, some 2), (1, 1, some 2, some 4),
        (1, 1, some 4, some 6), (1, 2, some 6, none)]
#guard (cuts gap (bridgeSteps ++ [(1, ⟨1, some 2⟩)])).isNone
#guard (cuts gap (bridgeSteps ++ [(1, ⟨1, some 6⟩)])).isNone

-- The empty bridge shares an index with the use but owns no occurrence.
#guard (cuts gap bridgeSteps).any fun s =>
  decide (¬ s.Owns ⟨0, 1⟩ param.anchor ∧ ¬ s.Owns ⟨0, 1⟩ (argument 0).anchor ∧
    s.Owns ⟨0, 2⟩ (argument 0).anchor)

-- Reject odd points, cuts before availability or after the use, missing
-- endpoints, an out-of-range occurrence index and an absent slice.
#guard (cuts gap [(0, ⟨1, some 3⟩)]).isNone
#guard (cuts gap [(0, ⟨1, some 0⟩)]).isNone
#guard (cuts gap [(0, ⟨1, some 8⟩)]).isNone
#guard (cuts gap [(0, ⟨0, some 2⟩)]).isNone
#guard (cuts gap [(0, ⟨2, some 6⟩)]).isNone
#guard (cuts gap [(0, ⟨3, none⟩)]).isNone
#guard (cuts gap [(1, first.2)]).isNone

-- An assigned predecessor supplies both children. It cannot itself be split.
private def assigned : Assignment (one [param, input, repeated, recovery]) where
  slices i := by
    have eq : i = ⟨0, by decide⟩ := Subsingleton.elim (α := Fin 1) i 0
    subst i
    exact [⟨0, 2, none, some (.physical (.reg ⟨0⟩))⟩, ⟨2, 4, some 2, none⟩]

example : assigned.Valid machine := by decide
#guard (assigned.split ⟨0, by decide⟩ 0 ⟨1, some 2⟩).isNone
#guard (assigned.split ⟨0, by decide⟩ 1 ⟨3, some 2⟩).any fun s =>
  decide (s.Valid machine) && s.occupants.map Occupant.coverage == [[⟨1, 3⟩]]

-- A repeated transfer point and a split inside an empty slice both spend budget.
#guard (cuts fan incomingFirst).map Assignment.remainingSplitBudget == some 2
#guard (cuts gap bridgeSteps).map Assignment.remainingSplitBudget == some 3
#guard (cuts gap (bridgeSteps ++ [(1, ⟨1, some 4⟩)])).map Assignment.remainingSplitBudget == some 2

end CloverJIT.Allocation.Examples
