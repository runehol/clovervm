import CloverJIT.Allocation.LegalPlacements
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def weight : Weight target := fun _ _ => 0

-- Two disjoint slices share slot 0. Slot 1 conflicts with the selected
-- slice, and a narrow spill is in a different size class.
private def flexible (n : Nat) : Occ :=
  { param with position := n, anchor := .result ⟨n⟩ }

private abbrev slots : Array (Bundle target) :=
  #[⟨.gpr64Raw, [flexible 1]⟩, ⟨.gpr64Raw, [flexible 3]⟩,
    ⟨.gpr64Raw, [flexible 5]⟩, ⟨.gpr32Raw, [⟨1, .defn, .result ⟨10⟩, .anyLocation, false⟩]⟩,
    ⟨.simd64, [⟨5, .defn, .result ⟨11⟩, .anyLocation, false⟩]⟩]

private def occupied := do
  let s ← (Assignment.initial slots).place machine weight 0 0 (.spill ⟨8, 0⟩)
  let s ← s.place machine weight 1 0 (.spill ⟨8, 0⟩)
  let s ← s.place machine weight 2 0 (.spill ⟨8, 1⟩)
  s.place machine weight 3 0 (.spill ⟨4, 0⟩)

#guard occupied.any fun s =>
  let steps := s.legalPlacements machine weight ⟨4, 0⟩
  let spills := steps.filterMap fun step => match step.action with
    | .place (.spill id) => some id
    | _ => none
  steps.length == 6 && spills == [⟨8, 0⟩, ⟨8, 2⟩] &&
    (s.legalPlacements machine weight ⟨0, 0⟩).isEmpty &&
    (s.legalPlacements machine weight ⟨4, 1⟩).isEmpty &&
    -- Explicit actions cannot skip fresh slots.
    (s.place machine weight 4 0 (.spill ⟨8, 99⟩)).isNone

#guard freshSlot target .gpr32Raw [⟨8, 3⟩, ⟨4, 0⟩] == ⟨4, 1⟩

-- A fixed clobber can evict the temporary. In the reverse order only
-- the three remaining registers are available to the temporary.
private abbrev regs : Array (Bundle target) :=
  #[⟨.gpr64Raw, [temp]⟩, ⟨.gpr64Raw, [clobber]⟩]

#guard ((Assignment.initial regs).place machine weight 0 0 (.physical (.reg ⟨0⟩))).any fun s =>
  match s.legalPlacements machine weight ⟨1, 0⟩ with
  | [step] => decide (step.successor.Unassigned ⟨0, 0⟩)
  | _ => false

#guard ((Assignment.initial regs).place machine weight 1 0 (.physical (.reg ⟨0⟩))).any fun s =>
  (s.legalPlacements machine weight ⟨0, 0⟩).map (fun step => step.action.placementKey) ==
    [some (.inl (.reg .gpr 1)), some (.inl (.reg .gpr 2)), some (.inl (.reg .gpr 3))]

private def cell : Occ := { param with requirement := .fixedLocation (.stack ⟨16⟩) }
#guard Id.run do
  let s := Assignment.initial (T := target) #[⟨.gpr64Raw, [cell, recovery]⟩]
  let [step] := s.legalPlacements machine weight ⟨0, 0⟩ | return false
  let .place (.physical (.stack r)) := step.action | return false
  return r.byteOffset == 16

end CloverJIT.Allocation.Examples
