import CloverJIT.Allocation.Definitions
import CloverJIT.Allocation.RunSuppliers

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {frame : FrameLayout T} {scratch : Scratch T} {p : Position}

theorem Run.availableBefore_succ_iff (r : Run) (p : Position) :
    r.availableBefore (p + 1) ↔ r.interval.contains p := by
  simp only [availableBefore, interval, Interval.contains, Nat.lt_succ_iff, Nat.succ_le_iff]

namespace Assignment

/-- A definition can only write an occupied cell if it starts that very run. -/
theorem occupying_definition (part : s.Partitioned) (free : s.ConflictFree a)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) {d : T.ProgramStorage} {r : Run} {k : OccurrenceAnchor}
    (mem : (r, d) ∈ s.assignedRuns frame) (here : r.interval.contains p)
    (written : (.definition k p, d) ∈ s.assignedOrigins frame) :
    r.origin = .definition k p := by
  obtain ⟨⟨t, e⟩, ht, eq⟩ := List.mem_map.mp written
  obtain ⟨org, rfl⟩ := Prod.mk.inj eq
  change t.origin = .definition k p at org
  have atStart : t.interval.contains p := by
    have positive : t.origin.start < t.stop := assignedRun_nonempty part ht
    rw [org, Origin.start] at positive
    exact ⟨by simp [Run.interval, org, Origin.start], positive⟩
  rw [occupyingRun_eq part free wf target laws mem ht here atStart, org]

/-- Definitions establish agreement for new runs and leave all other
    occupied runs unchanged. This advances a single numerical position. -/
theorem definitions_preserve_agreement (part : s.Partitioned) (free : s.ConflictFree a)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) {V : Type} {expected : T.AllocationType → OccurrenceAnchor → V}
    {transferred after : AnyStorage T → V}
    (before : s.Agrees frame expected transferred (Run.availableAfter p))
    (defs : s.DefinitionsApplied frame p expected transferred after) :
    s.Agrees frame expected after (Run.availableBefore (p + 1)) := by
  intro i x out hx l loc r hr available k q supply
  have here := (r.availableBefore_succ_iff p).mp available
  have mem := mem_assignedRuns (frame := frame) hx loc hr
  by_cases newDef : r.origin = .definition k p
  · exact defs.writes (mem_bundleRuns hx loc hr) newDef
  have prior : r.availableAfter p := by
    refine ⟨here.1, here.2, ?_⟩
    rcases Nat.lt_or_eq_of_le here.1 with earlier | same
    · exact Or.inl earlier
    · change r.origin.start = p at same
      cases org : r.origin with
      | incoming point =>
        rw [org, Origin.start] at same
        exact Or.inr (congrArg Origin.incoming same)
      | definition anchor point =>
        rw [org, Origin.start] at same
        simp [Run.supplier, org] at supply
        exact False.elim (newDef (by rw [org, supply.1, same]))
  rw [defs.preserves]
  · exact before i x out hx l loc r hr prior k q supply
  · intro anchor d written eq
    cases AnyStorage.program.inj eq
    have org := occupying_definition part free wf target laws mem here written
    simp [Run.supplier, org] at supply
    exact newDef (by rw [org, supply.1])

end Assignment
end CloverJIT.Allocation
