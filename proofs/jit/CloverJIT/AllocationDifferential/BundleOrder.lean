import CloverJIT.Allocation.PackingProofs

namespace CloverJIT.AllocationDifferential

open Allocation

variable {T : Target} {a : AllocationTarget T} {s : LiveRangeScan T} {bs : Array (Bundle T)}

def firstAnchor (b : Bundle T) : Option OccurrenceAnchor :=
  b.occurrences.head?.map (·.anchor)

private theorem first_sublist (xs : List (Bundle T)) (valid : ∀ b ∈ xs, WellFormedBundle a b) :
    ∃ ids : List OccurrenceAnchor, xs.map firstAnchor = ids.map some ∧
      ids.Sublist ((xs.flatMap Bundle.entries).map (fun e => e.snd.anchor)) := by
  induction xs with
  | nil => exact ⟨[], rfl, .slnil⟩
  | cons b xs ih =>
    obtain ⟨o, os, eq, _⟩ := (valid b (by simp)).leadingDefinition
    obtain ⟨ids, he, sub⟩ := ih (fun x hx => valid x (by simp [hx]))
    refine ⟨o.anchor :: ids, ?_, ?_⟩
    · rw [List.map_cons, he]
      simp [firstAnchor, eq]
    · rw [List.flatMap_cons, List.map_append]
      have one : [o.anchor].Sublist (b.entries.map (fun e => e.snd.anchor)) := by
        simp [Bundle.entries, eq]
      exact one.append sub

/-- Every packed bundle has a key, and the keys never tie. -/
theorem firstAnchors_unique (h : PackingCorrect a s bs) :
    ∃ ids : List OccurrenceAnchor, bs.toList.map firstAnchor = ids.map some ∧ ids.Nodup := by
  obtain ⟨ids, eq, sub⟩ := first_sublist bs.toList (a := a) (by simpa using h.valid)
  exact ⟨ids, eq, h.unique.sublist sub⟩

private def sortKey (b : Bundle T) : List Nat :=
  match firstAnchor b with
  | some (.operand id i) => [0, id.index, i]
  | some (.result id) => [1, id.index]
  | some (.temporary id i) => [2, id.index, i]
  | some (.clobber id i) => [3, id.index, i]
  | some (.edgeArgument id i) => [4, id.index, i]
  | none => []

def canonical (bundles : Array (Bundle T)) : Array (Bundle T) :=
  (bundles.toList.mergeSort (fun l r => decide (sortKey l ≤ sortKey r))).toArray

theorem canonical_correct (h : PackingCorrect a s bs) : PackingCorrect a s (canonical bs) := by
  have perm : (canonical bs).toList.Perm bs.toList := by
    rw [canonical, List.toList_toArray]
    exact List.mergeSort_perm _ _
  have same (b : Bundle T) : b ∈ canonical bs ↔ b ∈ bs := by
    simpa using (perm.mem_iff (a := b))
  have entries := perm.flatMap_right Bundle.entries
  constructor
  · exact fun b hb => h.valid b ((same b).mp hb)
  · intro r hr
    obtain ⟨b, hb, hg⟩ := h.groups r hr
    exact ⟨b, (same b).mpr hb, hg⟩
  · exact entries.trans h.conserved
  · exact (entries.symm.map _).nodup h.unique

end CloverJIT.AllocationDifferential
