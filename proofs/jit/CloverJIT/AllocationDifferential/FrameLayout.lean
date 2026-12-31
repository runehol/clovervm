import CloverJIT.AllocationDifferential.Target
import CloverJIT.Allocation.ReferenceStrategy

namespace CloverJIT.AllocationDifferential

open Allocation MaterializerDifferential

def spillOffset (id : SpillSlotId) : Int := -8 * (id.index + 1 : Int)

def frameLayout (cfg : Config) : FrameLayout target :=
  fun _ id => ⟨cfg.fixedCells.length + id.index, ⟨.spillSlot, spillOffset id⟩⟩

variable {cfg : Config} {bs : Array (Bundle target)} {s : Assignment bs}

/-- Only slots used by the final assignment constrain the fixture layout. -/
abbrev EightByteSpills (s : Assignment bs) : Prop :=
  ∀ id ∈ s.usedSlots, id.size = 8

private theorem slotSize (supported : EightByteSpills s)
    {t : target.AllocationType} {id : SpillSlotId} (used : s.UsesLocation (t := t) (.spill id)) :
    id.size = 8 := by
  obtain ⟨_, mem⟩ := used
  obtain ⟨i, hi, row⟩ := List.mem_flatMap.mp mem
  obtain ⟨⟨x, out⟩, pair, eq⟩ := List.mem_filterMap.mp row
  have hx : x ∈ s.slices i := by
    rw [← SliceEntry.fst_entries (s.slices i)]
    exact List.mem_map_of_mem pair
  obtain ⟨l, assigned, eq⟩ := Option.map_eq_some_iff.mp eq
  cases eq
  exact supported _ (List.mem_flatMap.mpr
    ⟨i, hi, List.mem_filterMap.mpr ⟨x, hx, by simp [assigned]⟩⟩)

theorem frameLayoutLaws (legal : s.LocationsLegal (machine cfg)) (supported : EightByteSpills s) :
    FrameLayoutLaws (machine cfg) s (frameLayout cfg) where
  spillAligned := by
    intro t id used
    change (spillOffset id) % (id.size : Int) = 0
    rw [slotSize supported used]
    unfold spillOffset
    omega
  sameLocation _ _ _ := rfl
  distinctSlots := by
    intro t u i j x y ne
    have ix := slotSize supported x
    have jy := slotSize supported y
    have wi : t.width = 8 := (legal.used_valid x).symm.trans ix
    have wj : u.width = 8 := (legal.used_valid y).symm.trans jy
    have distinct : i.index ≠ j.index := by
      intro eq
      apply ne
      cases i; cases j; simp_all
    simp [machine, interferes, frameLayout, spillOffset, target, partialOverlap, wi, wj]
    omega
  spillFixed := by
    intro t u id cell _ y
    have fixed : cell.location.area ≠ .spillSlot :=
      by simpa using (Bool.and_eq_true_iff.mp (legal.used_valid y)).1
    simp [machine, interferes, frameLayout, target, partialOverlap, Ne.symm fixed]
    grind

end CloverJIT.AllocationDifferential
