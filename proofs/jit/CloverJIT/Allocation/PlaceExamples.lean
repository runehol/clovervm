import CloverJIT.Allocation.RegisterProgress
import CloverJIT.Allocation.Termination
import CloverJIT.Allocation.PlaceProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def benefit : Weight target := fun xs _ =>
  (xs.filter (·.benefitsFromRegister)).length

private def priority (xs : List Occ) (p q : Option Position := none) :=
  let x : Slice target .gpr64Raw := ⟨0, xs.length, p, none⟩
  x.priority benefit xs q

#guard priority [clobber] == ⟨3, 0⟩
#guard priority [temp] == ⟨2, 0⟩
#guard priority [input] (some 2) == ⟨1, 0⟩
#guard priority [result] == ⟨1, 0⟩
#guard priority [param] == ⟨0, 0⟩
#guard priority [] (some 2) (some 4) == ⟨0, 0⟩
#guard priority [param, input] == ⟨0, 1⟩
#guard priority [clobber, { result with position := 5 }] == ⟨0, 1⟩

-- Minimum coverage is insufficient for rank two when a Late use can split.
private def lateRead : Occ :=
  { recovery with requirement := .anyRegister, benefitsFromRegister := true }
#guard priority [lateRead] (some 2) == ⟨2, 0⟩
#guard priority [lateRead] (some 2) (some 4) == ⟨0, 1⟩

private def assignedBits {bs : Array (Bundle target)} (s : Assignment bs) :=
  (List.finRange bs.size).map fun i => (s.slices i).map fun x => x.location.isSome

-- The input and result share x0. Their neighbouring parameter is already
-- assigned there too, ending exactly at the temporary's start.
private abbrev halves : Array (Bundle target) :=
  #[⟨.gpr64Raw, [param, input, result]⟩, ⟨.gpr64Raw, [temp]⟩, ⟨.gpr64Raw, [clobber]⟩]

private def occupied := do
  let s ← (Assignment.initial halves).split 0 0 ⟨1, some 2⟩
  let s ← s.split 0 1 ⟨2, none⟩
  let s ← s.place machine benefit 0 0 (.physical (.reg ⟨0⟩))
  let s ← s.place machine benefit 0 1 (.physical (.reg ⟨0⟩))
  s.place machine benefit 0 2 (.physical (.reg ⟨0⟩))

#guard occupied.any fun s =>
  decide (s.Valid machine) && assignedBits s == [[true, true, true], [false], [false]]
#guard occupied.any fun s => (s.place machine benefit 0 1 (.physical (.reg ⟨1⟩))).isNone
#guard occupied.any fun s => (s.place machine benefit 1 0 (.spill ⟨8, 0⟩)).isNone
#guard occupied.any fun s => (s.place machine benefit 1 1 (.physical (.reg ⟨0⟩))).isNone
#guard occupied.any fun s => (s.place machine benefit 2 0 (.physical (.reg ⟨1⟩))).isNone

private def displaced := occupied.bind fun s =>
  s.place machine benefit 1 0 (.physical (.reg ⟨0⟩))

#guard displaced.any fun s =>
  decide (s.Valid machine) && assignedBits s == [[true, false, false], [true], [false]]
#guard displaced.any fun s => (s.place machine benefit 0 1 (.physical (.reg ⟨0⟩))).isNone

-- A fixed clobber evicts the temporary or the Late result. Its presence
-- blocks the temporary even though the Early use has lower priority.
#guard displaced.any fun s =>
  (s.place machine benefit 2 0 (.physical (.reg ⟨0⟩))).any fun t =>
    assignedBits t == [[true, false, false], [false], [true]]

private def blocked := occupied.bind fun s =>
  s.place machine benefit 2 0 (.physical (.reg ⟨0⟩))
#guard blocked.any fun (s : Assignment halves) =>
  assignedBits s == [[true, true, false], [false], [true]] &&
    (s.place machine benefit 1 0 (.physical (.reg ⟨0⟩))).isNone

-- A rank-zero slice can displace a colder sibling, but never an equal.
private abbrev siblings : Array (Bundle target) :=
  #[⟨.gpr64Raw, [param, { input with requirement := .anyLocation }, recovery]⟩]
private def siblingsState := (Assignment.initial siblings).split 0 0 ⟨2, some 2⟩
private def cold (w : Weight target) := siblingsState.bind fun s =>
  s.place machine w 0 1 (.physical (.reg ⟨0⟩))
private def zero : Weight target := fun _ _ => 0
#guard (cold zero).any fun s =>
  (s.place machine zero 0 0 (.physical (.reg ⟨0⟩))).isNone
#guard (cold benefit).any fun s =>
  (s.place machine benefit 0 0 (.physical (.reg ⟨0⟩))).any fun t =>
    decide (t.Valid machine) && assignedBits t == [[true, false]]

-- The same priority advantage displaces the sole occupant of a logical spill.
private def spilled := siblingsState.bind fun s => s.place machine benefit 0 1 (.spill ⟨8, 0⟩)
#guard spilled.any fun s =>
  (s.place machine benefit 0 0 (.spill ⟨8, 0⟩)).any fun t =>
    decide (t.Valid machine) && assignedBits t == [[true, false]] &&
      freshSlot target .gpr64Raw t.usedSlots == ⟨8, 1⟩
#guard spilled.any fun s => (s.place machine benefit 0 0 (.spill ⟨4, 1⟩)).isNone
#guard spilled.any fun s =>
  (s.place machine benefit 0 0 (.spill (freshSlot target .gpr64Raw [⟨8, 0⟩]))).any fun t =>
    decide (t.Valid machine) && assignedBits t == [[true, true]]

-- A touching interval may reuse an existing slot across register classes.
private abbrev reuse : Array (Bundle target) :=
  #[⟨.gpr64Raw, [param]⟩, ⟨.simd64, [{ other with position := 2 }]⟩]
private def reused := do
  let s ← (Assignment.initial reuse).place machine benefit 0 0 (.spill ⟨8, 0⟩)
  s.place machine benefit 1 0 (.spill ⟨8, 0⟩)
#guard reused.any fun s => decide (s.Valid machine) && assignedBits s == [[true], [true]]

-- Fixed stack storage is a compulsory location, so it can evict a
-- splittable occupant even when that occupant also has a fixed definition.
private def cell : Occ := { param with requirement := .fixedLocation (.stack ⟨0⟩) }
private abbrev fixedCell : Array (Bundle target) :=
  #[⟨.gpr64Raw, [cell, recovery]⟩, ⟨.gpr64Raw, [{ cell with position := 3, anchor := .result ⟨3⟩ }]⟩]
private def stackEviction := do
  let s ← (Assignment.initial fixedCell).place machine benefit 0 0 (.physical (.stack ⟨0⟩))
  s.place machine benefit 1 0 (.physical (.stack ⟨0⟩))
#guard stackEviction.any fun s => decide (s.Valid machine) && assignedBits s == [[false], [true]]

-- The temporary evicts both halves. The pending count grows from two
-- to three, but the higher bit cleared by placement outweighs both victims.
#guard occupied.any fun s => s.pendingBits benefit == 0b11000
#guard displaced.any fun s => s.pendingBits benefit == 0b10110
#guard Pending.bits [(⟨0, 40⟩, false), (⟨0, 80⟩, true), (⟨0, 60⟩, false)] == 0b100
#guard Pending.bits [(⟨0, 40⟩, true), (⟨0, 80⟩, false), (⟨0, 60⟩, true)] == 0b011
#guard Pending.bits [(⟨0, 5⟩, false), (⟨0, 5⟩, true)] == 0b01

-- Neither half blocks the full temporary. Placement evicts both halves
-- in the displaced example above. The fixed clobber is still pending.
#guard occupied.any fun s =>
  (s.blockers machine .gpr64Raw temp.minimumCoverage).isEmpty &&
  s.blockers machine .gpr64Raw input.minimumCoverage == [(.reg .gpr 0, input.anchor)] &&
  s.blockers machine .gpr64Raw result.minimumCoverage == [(.reg .gpr 0, result.anchor)]

-- An evictable prefix contributes two distinct demands for x0. The last
-- operand can still evict it. Tagged GPRs share the register class.
private def third : Occ := { input with anchor := .operand ⟨1⟩ 2 }
private abbrev triple : Array (Bundle target) :=
  #[⟨.gpr64Raw, [param, input, repeated, third]⟩]
private def repeatedUses := do
  let s ← (Assignment.initial triple).split 0 0 ⟨3, some 2⟩
  s.place machine zero 0 0 (.physical (.reg ⟨0⟩))

#guard repeatedUses.any fun s =>
  let expected := [(Storage.reg .gpr 0, input.anchor), (.reg .gpr 0, repeated.anchor)]
  decide (s.Valid machine) &&
  s.blockers machine .gpr64Raw third.minimumCoverage == expected &&
  s.blockers machine .gpr64Tagged third.minimumCoverage == expected &&
  (s.blockers machine .simd64 third.minimumCoverage).isEmpty &&
  (s.place machine zero 0 1 (.physical (.reg ⟨0⟩))).any fun t =>
    decide (t.Valid machine) && assignedBits t == [[false, true]]

end CloverJIT.Allocation.Examples
