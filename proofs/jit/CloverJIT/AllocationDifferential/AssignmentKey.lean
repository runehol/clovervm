import CloverJIT.Allocation.Assignment
import CloverJIT.MaterializerDifferential.Target

namespace CloverJIT.AllocationDifferential

open Allocation MaterializerDifferential

/-- Preserve the access itself. Two fixed cells can have the same physical
    extent but different fixture indices. The bundle supplies the type. -/
inductive AccessKey where
  | reg (index : Fin 64)
  | stack (index : Nat) (byteOffset : Int)
  | spill (size index : Nat)
  deriving DecidableEq, Hashable

private def accessKey {ty : target.AllocationType} : Location target ty → AccessKey
  | .physical (.reg r) => .reg r
  | .physical (.stack cell) => .stack cell.index cell.byteOffset
  | .spill id => .spill id.size id.index

private theorem access_injective {ty : target.AllocationType} :
    Function.Injective (accessKey (ty := ty)) := by
  rintro (⟨_ | ⟨_, _⟩⟩ | ⟨_, _⟩) (⟨_ | ⟨_, _⟩⟩ | ⟨_, _⟩) <;> simp [accessKey]

private def sliceKey {ty : target.AllocationType} (x : Slice target ty) :=
  (x.beginIdx, x.endIdx, x.incoming, x.location.map accessKey)

private theorem slice_injective {ty : target.AllocationType} :
    Function.Injective (sliceKey (ty := ty)) := by
  rintro ⟨b, e, p, l⟩ ⟨b', e', p', l'⟩ h
  simp only [sliceKey, Prod.mk.injEq] at h
  obtain ⟨rfl, rfl, rfl, eq⟩ := h
  rw [Option.map_injective access_injective eq]

/-- One ordered row per immutable bundle. The index keeps keys from different
    packings separate without storing the bundles in the visited set. -/
structure AssignmentKey (bs : Array (Bundle target)) where
  rows : List (List (Nat × Nat × Option Allocation.Position × Option AccessKey))
  deriving DecidableEq, Hashable

variable {bs : Array (Bundle target)}

def assignmentKey (s : Assignment bs) : AssignmentKey bs :=
  ⟨(List.finRange bs.size).map fun i => (s.slices i).map sliceKey⟩

theorem assignmentKey_eq_iff {s t : Assignment bs} :
    assignmentKey s = assignmentKey t ↔ s = t := by
  refine ⟨fun h => ?_, congrArg assignmentKey⟩
  simp only [assignmentKey, AssignmentKey.mk.injEq, List.map_inj_left] at h
  apply congrArg Assignment.mk
  funext i
  exact (List.map_inj_right (f := sliceKey) (fun _ _ eq => slice_injective eq)).mp (h i (List.mem_finRange i))

/-- A hash collision alone cannot suppress a new assignment. -/
theorem visited_insert (seen : Std.HashSet (AssignmentKey bs)) (s t : Assignment bs) :
    (seen.insert (assignmentKey s)).contains (assignmentKey t) = true ↔
      s = t ∨ seen.contains (assignmentKey t) = true := by
  simp only [Std.HashSet.contains_insert, Bool.or_eq_true, beq_iff_eq, assignmentKey_eq_iff]

end CloverJIT.AllocationDifferential
