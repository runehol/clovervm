import CloverJIT.Allocation.OriginKeys

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {s : Assignment bs}
  {frame : FrameLayout T} {p : Position} {V : Type}
  {expected : T.AllocationType → OccurrenceAnchor → V} {before after : AnyStorage T → V}

/-- The input state already includes the transfers at p. Only definitions
    at this position can change it. Scratch storage is preserved as well. -/
structure DefinitionsApplied (s : Assignment bs) (frame : FrameLayout T) (p : Position)
    (expected : T.AllocationType → OccurrenceAnchor → V) (before after : AnyStorage T → V) : Prop where
  writes : ∀ {i r d k}, (r, d) ∈ s.bundleRuns frame i → r.origin = .definition k p →
    after (.program d) = expected bs[i].allocationType k
  preserves : ∀ loc, (∀ k d, (.definition k p, d) ∈ s.assignedOrigins frame →
    loc ≠ .program d) → after loc = before loc

/-- A witness for the existence proof. Ignore incoming origins, even if
    they start at the position being queried. -/
private def writer (s : Assignment bs) (frame : FrameLayout T) (p : Position)
    (loc : AnyStorage T) : Option (Fin bs.size × OccurrenceAnchor) :=
  (List.finRange bs.size).findSome? fun i =>
    (s.bundleRuns frame i).findSome? fun (r, d) =>
      match r.origin with
      | .definition k q => if p = q ∧ loc = .program d then some (i, k) else none
      | .incoming _ => none

private theorem writer_spec (s : Assignment bs) (frame : FrameLayout T) (p : Position)
    (loc : AnyStorage T) :
    match writer s frame p loc with
    | some (i, k) => ∃ r d, (r, d) ∈ s.bundleRuns frame i ∧
        r.origin = .definition k p ∧ loc = .program d
    | none => ∀ k d, (.definition k p, d) ∈ s.assignedOrigins frame → loc ≠ .program d := by
  unfold writer
  split
  · rename_i hit
    obtain ⟨_, i, _, _, found, _⟩ := List.findSome?_eq_some_iff.mp hit
    obtain ⟨pre, ⟨r, d⟩, post, eq, inner, _⟩ := List.findSome?_eq_some_iff.mp found
    cases org : r.origin with
    | incoming => simp [org] at inner
    | definition k q =>
      simp [org] at inner
      obtain ⟨⟨rfl, same⟩, rfl, rfl⟩ := inner
      exact ⟨r, d, eq ▸ List.mem_append_right _ List.mem_cons_self, org, same⟩
  · rename_i miss
    intro k d mem
    obtain ⟨i, r, hr, org⟩ := mem_assignedOrigins_iff.mp mem
    have inner := List.findSome?_eq_none_iff.mp miss i (List.mem_finRange _)
    simpa [org] using List.findSome?_eq_none_iff.mp inner (r, d) hr

/-- Determinism needs no allocation hypotheses once both states satisfy
    the definition and preservation clauses. -/
theorem DefinitionsApplied.unique {other : AnyStorage T → V}
    (h : s.DefinitionsApplied frame p expected before after)
    (g : s.DefinitionsApplied frame p expected before other) : after = other := by
  funext loc
  have spec := writer_spec s frame p loc
  split at spec
  · obtain ⟨r, d, mem, org, rfl⟩ := spec
    exact (h.writes mem org).trans (g.writes mem org).symm
  · exact (h.preserves loc spec).trans (g.preserves loc spec).symm

theorem definitionsApplied_exists_unique (unique : (s.originKeys frame).Nodup)
    (p : Position) (expected : T.AllocationType → OccurrenceAnchor → V) (before : AnyStorage T → V) :
    ∃ after, s.DefinitionsApplied frame p expected before after ∧
      ∀ other, s.DefinitionsApplied frame p expected before other → other = after := by
  let result := fun loc => ((writer s frame p loc).map (fun (i, k) => expected bs[i].allocationType k)).getD (before loc)
  suffices h : s.DefinitionsApplied frame p expected before result from
    ⟨result, h, fun _ g => g.unique h⟩
  constructor
  · intro i r d k mem org
    have written := mem_assignedOrigins_iff.mpr ⟨i, r, mem, org⟩
    have spec := writer_spec s frame p (.program d)
    unfold result
    cases hit : writer s frame p (.program d) <;> rw [hit] at spec
    · exact (spec k d written rfl).elim
    · obtain ⟨t, e, found, other, eq⟩ := spec
      cases AnyStorage.program.inj eq
      have owner := originKey_owner unique mem found (by rw [org, other]; rfl) rfl
      have anchor := definitionAnchor_eq unique written
        (mem_assignedOrigins_iff.mpr ⟨_, t, found, other⟩)
      simp [owner, anchor]
  · intro loc miss
    have spec := writer_spec s frame p loc
    unfold result
    cases hit : writer s frame p loc <;> rw [hit] at spec
    · rfl
    · obtain ⟨r, d, found, org, eq⟩ := spec
      exact (miss _ d (mem_assignedOrigins_iff.mpr ⟨_, r, found, org⟩) eq).elim

end CloverJIT.Allocation.Assignment
