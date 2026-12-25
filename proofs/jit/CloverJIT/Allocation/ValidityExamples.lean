import CloverJIT.Allocation.RunSuppliers
import CloverJIT.Allocation.OriginKeys
import CloverJIT.Allocation.ValidityProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private abbrev Loc := Location target .gpr64Raw
private def reg (i : Fin 8) : Loc := .physical (.reg ⟨i⟩)
private def part (i j : Nat) (p : Option Position) (loc : Option Loc := none) :
    Slice target .gpr64Raw := ⟨i, j, p, loc⟩

-- An outgoing point cannot truncate a retained use. A later definition
-- starts a new interval and leaves the gap free.
example : (part 0 2 none).coverage [param, input] (some 2) = [⟨1, 3⟩] := by decide
example : (part 1 2 (some 2)).coverage [param, recovery] none = [⟨2, 4⟩] := by decide
example : (part 1 1 (some 2)).coverage [param, argument 0] (some 6) = [⟨2, 6⟩] := by decide
example : (part 0 3 none).coverage [param, input, { result with position := 9 }] none =
    [⟨1, 3⟩, ⟨9, 10⟩] := by decide

private def suppliers (os : List Occ) (ss : List (Slice target .gpr64Raw)) :=
  (Slice.withOutgoing ss).flatMap fun (s, out) =>
    (s.runs os out).map fun r => r.supplier os s

-- Both receivers at 2 share the parameter, even with distinct begin indices.
example : suppliers [param, input, repeated]
    [part 0 1 none, part 1 2 (some 2), part 2 3 (some 2)] =
    List.replicate 3 (some (param.anchor, 1)) := by decide

-- An empty bridge receives at 2 and supplies the next slice at 6.
example : suppliers [param, argument 0]
    [part 0 1 none, part 1 1 (some 2), part 1 2 (some 6)] =
    List.replicate 3 (some (param.anchor, 1)) := by decide

-- The incoming run and the final run of the middle slice differ.
example : suppliers [param, input, result, argument 0]
    [part 0 1 none, part 1 3 (some 2), part 3 4 (some 6)] =
    [some (param.anchor, 1), some (param.anchor, 1),
     some (result.anchor, 3), some (result.anchor, 3)] := by decide

private def single (os : List Occ) (ss : List (Slice target .gpr64Raw)) :
    Assignment (T := target) #[⟨.gpr64Raw, os⟩] where
  slices i := by
    have eq : i = ⟨0, by simp⟩ := Subsingleton.elim (α := Fin 1) i 0
    subst i
    exact ss

-- The retained Early use and the other destination overlap in one bundle.
private def shared (r : Fin 8) := single [param, input, repeated]
  [part 0 2 none (some (reg 0)), part 2 3 (some 2) (some (reg r))]
example : (shared 1).Valid machine := by decide
example : ¬ (shared 0).Valid machine := by decide
example : (shared 0).LocationsLegal machine := by decide
example : ¬ (shared 0).ConflictFree machine := by decide

-- Two receipts at position 2. The second receiver also owns a later
-- definition, while the last slice has no assigned storage yet.
private def pending (r : Fin 8) := single
  [param, input, repeated, result, { input with position := 4, anchor := .operand ⟨2⟩ 0 }]
  [part 0 1 none (some (reg 0)), part 1 2 (some 2) (some (reg 1)),
   part 2 4 (some 2) (some (reg r)), part 4 5 (some 4)]

private def frame : FrameLayout target := fun _ _ => ⟨0⟩

example : (pending 2).Valid machine := by decide
example : (pending 2).assignedRuns frame =
    [(⟨.definition param.anchor 1, 2⟩, .reg .gpr 0),
     (⟨.incoming 2, 3⟩, .reg .gpr 1), (⟨.incoming 2, 3⟩, .reg .gpr 2),
     (⟨.definition result.anchor 3, 4⟩, .reg .gpr 2)] := by decide

-- Different start keys can still conflict in the middle of a run.
example : ((shared 0).originKeys frame).Nodup := by decide
example : ¬ ((((shared 0).assignedRuns frame).filter
    fun x => decide (x.1.interval.contains 2)).map Prod.snd).Nodup := by decide

example : (pending 2).originKeys frame =
    [(1, .reg .gpr 0), (2, .reg .gpr 1), (2, .reg .gpr 2), (3, .reg .gpr 2)] := by decide
example : ¬ (pending 1).ConflictFree machine := by decide
example : ¬ ((pending 1).originKeys frame).Nodup := by decide

private def fixed (i : Fin 8) : Occ :=
  { input with requirement := .fixedLocation (.reg ⟨i⟩) }

-- Incompatible requirements are legal while pending. A fixed location
-- outside the pool can be used only if all requirements accept it.
example : (single [param, fixed 0, fixed 1] [part 0 3 none]).Valid machine := by decide
example : ¬ (single [param, fixed 0, fixed 1] [part 0 3 none (some (reg 0))]).Valid machine :=
  by decide
example : (part 0 1 none).accepts (machineWith [1]) [fixed 0] (reg 0) := by decide
example : ¬ (part 0 2 none).accepts (machineWith [1]) [fixed 0, input] (reg 0) := by decide
example : ¬ (part 0 1 none).accepts machine [fixed 6] (reg 6) := by decide
example : ¬ (part 0 1 none).accepts machine [input] (.spill ⟨8, 0⟩) := by decide
example : (part 1 1 (some 2)).accepts machine [param, input] (.spill ⟨8, 0⟩) := by decide
example : ¬ (part 1 1 (some 2)).accepts machine [param, input] (.spill ⟨4, 0⟩) := by decide

-- A full-instruction temporary conflicts with a Late clobber even
-- though their occurrences belong to different bundles.
private def twoBundles (r : Fin 8) :
    Assignment (T := target) #[⟨.gpr64Raw, [temp]⟩, ⟨.gpr64Raw, [clobber]⟩] where
  slices i := by
    match i with
    | ⟨0, _⟩ => exact [part 0 1 none (some (reg r))]
    | ⟨1, _⟩ => exact [part 0 1 none (some (reg 0))]
    | ⟨n + 2, h⟩ => simp at h; omega

example : (twoBundles 1).Valid machine := by decide
example : ¬ (twoBundles 0).ConflictFree machine := by decide

private def slot (ty : AArch64.AllocationType) (start : Nat) : Occupant target :=
  ⟨ty, .spill ⟨8, 0⟩, [⟨start, start + 2⟩]⟩

example : (slot .gpr64Raw 0).conflicts machine (slot .simd64 1) := by decide
example : ¬ (slot .gpr64Raw 0).conflicts machine (slot .simd64 2) := by decide
example : Location.interferes machine (reg 0)
    (Location.physical (.reg ⟨0⟩) : Location target .gpr32Raw) := by decide
example : ¬ Location.interferes machine (reg 0)
    (Location.physical (.reg ⟨0⟩) : Location target .simd64) := by decide
example : ¬ Location.interferes machine (.spill ⟨8, 0⟩ : Loc)
    (.physical (.stack ⟨0⟩) : Loc) := by decide

end CloverJIT.Allocation.Examples
