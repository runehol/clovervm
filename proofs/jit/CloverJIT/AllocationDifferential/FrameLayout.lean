import CloverJIT.AllocationDifferential.Target
import CloverJIT.Allocation.ReferenceStrategy

namespace CloverJIT.AllocationDifferential

open Allocation MaterializerDifferential

private def cellEnd (c : StackCell) : Int := c.byteOffset + c.size

/-- Begin at zero if no fixed cell extends above it. Include all declared
    cells, even those absent from this particular assignment. -/
private def fixedEnd (cfg : Config) : Int :=
  (0 :: cfg.fixedCells.map cellEnd).max (by simp)

def spillBase (cfg : Config) : Int := ((fixedEnd cfg + 7) / 8) * 8

def spillOffset (base : Int) (id : SpillSlotId) : Int := base + 8 * (id.index : Int)

/-- Fixed cells keep their fixture indices. Logical spill index i gets
    the i-th index after the fixed cells, regardless of register class. -/
def frameLayout (cfg : Config) : FrameLayout target :=
  let base := spillBase cfg
  let first := cfg.fixedCells.length
  fun _ id => ⟨first + id.index, spillOffset base id⟩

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

private theorem fixedBeforeBase {cell : StackCell} (mem : cell ∈ cfg.fixedCells) :
    cell.byteOffset + cell.size ≤ spillBase cfg := by
  have bound : cellEnd cell ≤ fixedEnd cfg :=
    List.le_max_of_mem (List.mem_cons_of_mem 0 (List.mem_map_of_mem (f := cellEnd) mem))
  unfold cellEnd at bound
  unfold spillBase
  omega

theorem frameLayoutLaws (legal : s.LocationsLegal (machine cfg)) (supported : EightByteSpills s) :
    FrameLayoutLaws (machine cfg) s (frameLayout cfg) where
  spillAligned := by
    intro t id used
    change (spillBase cfg + 8 * (id.index : Int)) % (id.size : Int) = 0
    rw [slotSize supported used]
    unfold spillBase
    omega
  sameOffset _ _ _ := rfl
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
    have valid : cfg.fixedCells[cell.index]? = some ⟨cell.byteOffset, u.width⟩ :=
      beq_iff_eq.mp (legal.used_valid y)
    have bound : cell.byteOffset + u.width ≤ spillBase cfg :=
      fixedBeforeBase (List.mem_of_getElem? valid)
    have pos : 0 < u.width := by cases u <;> decide
    simp [machine, interferes, frameLayout, spillOffset, target, partialOverlap]
    omega

end CloverJIT.AllocationDifferential
