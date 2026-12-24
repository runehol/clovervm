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

/-- Determinism needs no allocation hypotheses once both states satisfy
    the definition and preservation clauses. -/
theorem DefinitionsApplied.unique {other : AnyStorage T → V}
    (h : s.DefinitionsApplied frame p expected before after)
    (g : s.DefinitionsApplied frame p expected before other) : after = other := by
  funext loc
  by_cases hit : ∃ row ∈ s.assignedOrigins frame, loc = .program row.2 ∧
      (match row.1 with | .definition _ q => decide (q = p) | .incoming _ => false) = true
  · obtain ⟨⟨origin, d⟩, mem, rfl, pos⟩ := hit
    cases origin with
    | incoming => contradiction
    | definition k q =>
      change decide (q = p) = true at pos
      have := of_decide_eq_true pos
      subst p
      obtain ⟨i, r, hr, org⟩ := mem_assignedOrigins_iff.mp mem
      exact (h.writes hr org).trans (g.writes hr org).symm
  · have miss : ∀ k d, (.definition k p, d) ∈ s.assignedOrigins frame → loc ≠ .program d :=
      fun k d mem eq => hit ⟨_, mem, eq, by simp⟩
    exact (h.preserves loc miss).trans (g.preserves loc miss).symm

end CloverJIT.Allocation.Assignment
