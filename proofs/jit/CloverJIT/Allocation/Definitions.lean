import CloverJIT.Allocation.EdgeDestinations

namespace CloverJIT.Allocation.Assignment

variable {T : Target} {bs : Array (Bundle T)} {s : Assignment bs}
  {frame : FrameLayout T} {p : Position} {V : Type}
  {values : OccurrenceAnchor → V} {before after : AnyStorage T → V}

/-- The input state already includes the transfers at p. Only definitions
    at this position can change it. Scratch storage is preserved as well. -/
structure DefinitionsApplied (s : Assignment bs) (frame : FrameLayout T) (p : Position)
    (values : OccurrenceAnchor → V) (before after : AnyStorage T → V) : Prop where
  writes : ∀ {k d}, (.definition k p, d) ∈ s.assignedOrigins frame →
    after (.program d) = values k
  preserves : ∀ loc, (∀ k d, (.definition k p, d) ∈ s.assignedOrigins frame →
    loc ≠ .program d) → after loc = before loc

/-- A witness for the existence proof. Ignore incoming origins, even if
    they start at the position being queried. -/
private def writer (s : Assignment bs) (frame : FrameLayout T) (p : Position)
    (loc : AnyStorage T) : Option OccurrenceAnchor :=
  (s.assignedOrigins frame).findSome? fun
    | (.definition k q, d) => if p = q ∧ loc = .program d then some k else none
    | (.incoming _, _) => none

private theorem writer_spec (s : Assignment bs) (frame : FrameLayout T) (p : Position)
    (loc : AnyStorage T) :
    match writer s frame p loc with
    | some k => ∃ d, (.definition k p, d) ∈ s.assignedOrigins frame ∧ loc = .program d
    | none => ∀ k d, (.definition k p, d) ∈ s.assignedOrigins frame → loc ≠ .program d := by
  unfold writer
  split
  · rename_i hit
    obtain ⟨pre, ⟨org, d⟩, post, eq, found, _⟩ := List.findSome?_eq_some_iff.mp hit
    cases org with
    | incoming => contradiction
    | definition k q =>
      simp at found
      obtain ⟨⟨rfl, same⟩, rfl⟩ := found
      exact ⟨d, eq ▸ List.mem_append_right _ List.mem_cons_self, same⟩
  · rename_i miss
    intro k d mem
    simpa using List.findSome?_eq_none_iff.mp miss (.definition k p, d) mem

/-- Determinism needs no allocation hypotheses once both states satisfy
    the definition and preservation clauses. -/
theorem DefinitionsApplied.unique {other : AnyStorage T → V}
    (h : s.DefinitionsApplied frame p values before after)
    (g : s.DefinitionsApplied frame p values before other) : after = other := by
  funext loc
  have spec := writer_spec s frame p loc
  split at spec
  · obtain ⟨d, mem, rfl⟩ := spec
    exact (h.writes mem).trans (g.writes mem).symm
  · exact (h.preserves loc spec).trans (g.preserves loc spec).symm

theorem definitionsApplied_exists_unique (unique : (s.originKeys frame).Nodup)
    (p : Position) (values : OccurrenceAnchor → V) (before : AnyStorage T → V) :
    ∃ after, s.DefinitionsApplied frame p values before after ∧
      ∀ other, s.DefinitionsApplied frame p values before other → other = after := by
  let result := fun loc => ((writer s frame p loc).map values).getD (before loc)
  suffices h : s.DefinitionsApplied frame p values before result from
    ⟨result, h, fun _ g => g.unique h⟩
  constructor
  · intro k d mem
    have spec := writer_spec s frame p (.program d)
    unfold result
    cases hit : writer s frame p (.program d) <;> rw [hit] at spec
    · exact (spec k d mem rfl).elim
    · obtain ⟨d', found, eq⟩ := spec
      cases AnyStorage.program.inj eq
      cases definitionAnchor_eq unique mem found
      rfl
  · intro loc miss
    have spec := writer_spec s frame p loc
    unfold result
    cases hit : writer s frame p loc <;> rw [hit] at spec
    · rfl
    · obtain ⟨d, found, eq⟩ := spec
      exact (miss _ d found eq).elim

end CloverJIT.Allocation.Assignment
