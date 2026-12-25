import CloverJIT.Allocation.DefinitionWrites
import CloverJIT.Allocation.DefinitionAgreement
import CloverJIT.Allocation.IncomingTyping
import CloverJIT.Allocation.StorageCompatibility
import CloverJIT.Allocation.FeasibilityExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

-- The first definition occupies [1,2), the second [2,4).
private def simd : Occurrence target .simd64 :=
  ⟨2, .defn, .result ⟨1⟩, .anyLocation, false⟩

private def pair (x : Location target .gpr64Raw) (y : Location target .simd64) :
    Assignment (T := target) #[⟨.gpr64Raw, [param]⟩, ⟨.simd64, [simd]⟩] where
  slices i := by
    match i with
    | ⟨0, _⟩ => exact [⟨0, 1, none, some x⟩]
    | ⟨1, _⟩ => exact [⟨0, 1, none, some y⟩]
    | ⟨n+2, h⟩ => exact False.elim (by change n + 2 < 2 at h; omega)

private def slot : SpillSlotId := ⟨8, 0⟩
private def reuse := pair (.spill slot) (.spill slot)
private def atOffset (offset : Int) : FrameLayout target := fun _ _ => ⟨offset⟩
private def layout := atOffset 0

example : reuse.Valid machine := by decide

private theorem pair_occupants (x : Location target .gpr64Raw) (y : Location target .simd64) :
    (pair x y).occupants = [⟨.gpr64Raw, x, [⟨1, 2⟩]⟩, ⟨.simd64, y, [⟨2, 4⟩]⟩] := by
  rfl

private theorem usedSpill {t : target.AllocationType} {id : SpillSlotId}
    (used : reuse.UsesLocation (t := t) (.spill id)) :
    id = slot := by
  obtain ⟨_, mem⟩ := used
  rw [reuse, pair_occupants, List.mem_cons, List.mem_singleton] at mem
  rcases mem with h | h <;> cases h <;> rfl

private theorem noFixed {t : target.AllocationType} {cell : target.StackAccess t}
    (used : reuse.UsesLocation (.physical (.stack cell))) : False := by
  obtain ⟨_, mem⟩ := used
  rw [reuse, pair_occupants, List.mem_cons, List.mem_singleton] at mem
  rcases mem with h | h <;> cases h

private theorem alignedReuse (offset : Int) (aligned : offset % 8 = 0) :
    FrameLayoutLaws machine reuse (atOffset offset) where
  spillAligned x := by
    rw [usedSpill x]
    exact aligned
  sameOffset _ _ _ := rfl
  distinctSlots x y ne := (ne ((usedSpill x).trans (usedSpill y).symm)).elim
  spillFixed _ y := (noFixed y).elim

private theorem reuseLaws : FrameLayoutLaws machine reuse layout := alignedReuse 0 rfl

-- A negative offset is legal for both classes sharing the eight-byte slot.
example : FrameLayoutLaws machine reuse (atOffset (-24)) := alignedReuse (-24) (by decide)

example : (reuse.occupants.map (Occupant.project layout)).Pairwise
    fun x y => x.conflicts machine y = false :=
  Assignment.ConflictFree.project (by decide) machineLaws reuseLaws

private def reuseScan : LiveRangeScan target :=
  ⟨[range [param], ⟨.simd64, [simd]⟩], []⟩

-- Even without a transfer, both typed accesses to this slot belong to
-- the set over which publication establishes storage compatibility.
example : CompatibleStorage machine.interferes (reuse.ProjectedStorage layout) :=
  Assignment.compatibleStorage machineLaws reuseLaws (by decide)
    (scan := reuseScan) (by decide) (pack_correct machine reuseScan (by decide) [])

private def reusePub := reuse.publish layout (a := machine) (scan := reuseScan)
  (by decide) (pack_correct machine reuseScan (by decide) []) (by decide) (by decide)

private def typeBefore := reusePub.stateBefore reuseScan (by constructor <;> decide)
  expectedType (fun _ => none)

-- At 2 the SIMD definition has yet to write the shared cell. At 5 its
-- value is dead, but nothing has overwritten the last recorded type.
example (loc : AnyStorage target) : typeBefore 0 loc = none := rfl

example :
    let cell := AnyStorage.program (T := target) (.stack 0 8)
    typeBefore 1 cell = none ∧
    typeBefore 2 cell = some .gpr64Raw ∧
    typeBefore 3 cell = some .simd64 ∧
    typeBefore 4 cell = some .simd64 ∧
    typeBefore 5 cell = some .simd64 := by decide

-- The same physical slot can have two origins at different positions.
example : reuse.originKeys layout = [(1, .stack 0 8), (2, .stack 0 8)] := by decide
example : (reuse.originKeys layout).Nodup :=
  Assignment.originKeys_nodup (by decide) (by decide)
    (pack_correct machine reuseScan (by decide) []).valid
    machineLaws reuseLaws

-- At position 2 a new SIMD definition may overwrite the GPR value that
-- ended there. It supplies the shared slot before position 3.
example {V : Type} {values : OccurrenceAnchor → V} {before after : AnyStorage target → V}
    (agree : reuse.Agrees layout (fun _ => values) before (Run.availableAfter 2))
    (defs : reuse.DefinitionsApplied layout 2 (fun _ => values) before after) :
    after (.program (.stack 0 8)) = values simd.anchor := by
  have nextAgree := Assignment.definitions_preserve_agreement (by decide) (by decide)
    (pack_correct machine reuseScan (by decide) []).valid
    machineLaws reuseLaws agree defs
  exact nextAgree ⟨1, by decide⟩ ⟨0, 1, none, some (.spill slot)⟩ none List.mem_cons_self _ rfl
    ⟨.definition simd.anchor 2, 4⟩ List.mem_cons_self ⟨by decide, by decide⟩ _ 2 rfl

-- The published definition changes the type of the slot at the boundary.
example (σ : Typing target) :
    ∃ after, reuse.DefinitionsApplied layout 2
      expectedType σ after ∧
      after (.program (.stack 0 8)) = some .simd64 := by
  have defs := Assignment.published_definitionsApplied (s := reuse) (frame := layout)
    (by decide) (pack_correct machine reuseScan (by decide) []) (by decide) (by decide)
    (by decide) 2 expectedType σ
  exact ⟨_, defs, defs.writes (i := ⟨1, by decide⟩)
    (r := ⟨.definition simd.anchor 2, 4⟩) (k := simd.anchor) (by decide) rfl⟩

private theorem left (x : Location target .gpr64Raw) (y : Location target .simd64) :
    (pair x y).UsesLocation x :=
  ⟨[⟨1, 2⟩], by rw [pair_occupants]; exact List.mem_cons_self⟩

private theorem right (x : Location target .gpr64Raw) (y : Location target .simd64) :
    (pair x y).UsesLocation y :=
  ⟨[⟨2, 4⟩], by rw [pair_occupants]; exact .tail _ List.mem_cons_self⟩

-- The width check rejects sharing even when the intervals merely touch.
-- Padding the four-byte access to the next eight-byte frame boundary
-- leaves both its logical slot size and its physical access width intact.
private def narrowScan : LiveRangeScan target :=
  ⟨[range [param], ⟨.gpr32Raw, [⟨2, .defn, .result ⟨1⟩, .anyLocation, false⟩]⟩], []⟩

private def narrowPair (id : SpillSlotId) : Assignment (pack narrowScan []) where
  slices i := [{ Slice.whole (pack narrowScan [])[i] with
    location := some (.spill (if i.val = 0 then slot else id)) }]

example : WellFormed machine narrowScan ∧ Feasible machine narrowScan := by decide
example : (narrowPair slot).ConflictFree machine ∧ ¬ (narrowPair slot).LocationsLegal machine :=
  by decide
example : (narrowPair (freshSlot target .gpr32Raw [])).Valid machine := by decide
example : target.stackStorage (atOffset 8 .gpr32Raw (freshSlot target .gpr32Raw [])) = .stack 8 4 := rfl

example : target.stackStorage (layout .gpr64Raw slot) = target.stackStorage (layout .simd64 slot) :=
  reuseLaws.sameSlot machineLaws (by decide) slot (left _ _) (right _ _)

-- Even a single spill slot must be aligned when nothing else can alias it.
example : ¬ FrameLayoutLaws machine reuse (atOffset 1) := by
  intro laws
  exact (by decide : (1 : Int) % 8 ≠ 0) (laws.spillAligned (left _ _))

-- An offset chosen by register class would split one logical slot in two.
private def byClass : FrameLayout target :=
  fun t _ => ⟨if t.registerClass == .gpr then 0 else 8⟩

example : ¬ FrameLayoutLaws machine reuse byClass := by
  intro laws
  have eq := laws.sameSlot machineLaws (by decide) slot (left _ _) (right _ _)
  exact (by decide : (Storage.stack 0 8) ≠ .stack 8 8) eq

-- Distinct slots may not alias, even at disjoint lifetimes.
example : ¬ FrameLayoutLaws machine (pair (.spill slot) (.spill ⟨8, 1⟩)) layout := by
  intro laws
  exact laws.distinctSlots (left _ _) (right _ _) (by decide) (machineLaws.refl _)

example : ¬ FrameLayoutLaws machine (pair (.spill slot) (.physical (.stack ⟨0⟩))) layout := by
  intro laws
  exact laws.spillFixed (left _ _) (right _ _) (machineLaws.refl _)

end CloverJIT.Allocation.Examples
