import CloverJIT.Composition

namespace CloverJIT

variable {L : Type} [DecidableEq L] {cls : RegisterClass}

theorem lookup_of_not_mem {phase : Provenance L} {dst : L}
    (h : dst ∉ phase.map Assignment.dst) : lookup phase dst = dst := by
  have miss : phase.find? (fun a => decide (a.dst = dst)) = none := by
    rw [List.find?_eq_none]
    intro a ha eq
    exact h (List.mem_map.mpr ⟨a, ha, of_decide_eq_true eq⟩)
  simp [lookup, miss]

theorem lookup_of_mem {phase : Provenance L} {dst : L}
    (h : dst ∈ phase.map Assignment.dst) :
    ∃ a ∈ phase, a.dst = dst ∧ a.src = lookup phase dst := by
  unfold lookup
  split
  next a found =>
    have matchesDst := List.find?_some found
    exact ⟨a, List.mem_of_find?_eq_some found, of_decide_eq_true matchesDst, rfl⟩
  next miss =>
    obtain ⟨a, ha, rfl⟩ := List.mem_map.mp h
    exact False.elim (List.find?_eq_none.mp miss a ha (by simp))

theorem mem_distinctDestinations (phases : TransferSequence cls) (dst : ProgramLocation cls) :
    dst ∈ distinctDestinations phases ↔ ∃ p ∈ phases, dst ∈ p.assignments.map Assignment.dst := by
  rw [distinctDestinations, List.mem_eraseDups, List.mem_flatMap]

theorem scheduledOrigin_of_not_written {phases : TransferSequence cls}
    {dst : ProgramLocation cls} (h : dst ∉ distinctDestinations phases) :
    scheduledOrigin phases dst = dst := by
  induction phases with
  | nil => rfl
  | cons p ps ih =>
    have missing : dst ∉ p.assignments.map Assignment.dst ∧ dst ∉ distinctDestinations ps := by
      simpa only [distinctDestinations, List.mem_eraseDups, List.flatMap_cons,
        List.mem_append, not_or] using h
    change lookup p.assignments (scheduledOrigin ps dst) = dst
    rw [ih missing.2, lookup_of_not_mem missing.1]

theorem composedAssignment_spec {phases : TransferSequence cls}
    {a : Assignment (ProgramLocation cls)} (h : a ∈ composedAssignments phases) :
    a.dst ∈ distinctDestinations phases ∧ a.src = scheduledOrigin phases a.dst := by
  obtain ⟨dst, written, eq⟩ := List.mem_filterMap.mp h
  dsimp only at eq
  split at eq
  · contradiction
  · cases eq
    exact ⟨written, rfl⟩

/-- Composition preserves the origin of every program destination, including
    locations whose writes cancel and locations never written at all. -/
theorem compose_correct (phases : TransferSequence cls) (dst : ProgramLocation cls) :
    lookup (compose phases).val.assignments dst = scheduledOrigin phases dst := by
  change lookup (composedAssignments phases) dst = _
  by_cases h : dst = scheduledOrigin phases dst
  · have absent : dst ∉ (composedAssignments phases).map Assignment.dst := by
      rw [composedAssignments_destinations, List.mem_filter]
      exact fun hm => of_decide_eq_true hm.2 h
    exact (lookup_of_not_mem absent).trans h
  · have written : dst ∈ distinctDestinations phases := by
      apply Decidable.byContradiction
      intro missing
      exact h (scheduledOrigin_of_not_written missing).symm
    have retained : dst ∈ (composedAssignments phases).map Assignment.dst := by
      rw [composedAssignments_destinations]
      exact List.mem_filter.mpr ⟨written, decide_eq_true h⟩
    obtain ⟨a, ha, rfl, eq⟩ := lookup_of_mem retained
    exact eq.symm.trans (composedAssignment_spec ha).2

/-- A program location used as either endpoint in the scheduled sequence. -/
def MentionsLocation (phases : TransferSequence cls) (loc : ProgramLocation cls) : Prop :=
  ∃ p ∈ phases, ∃ a ∈ p.assignments, a.dst = loc ∨ a.src = loc

/-- A changed origin must come from a source read by some phase. -/
theorem scheduledOrigin_source (phases : TransferSequence cls) (dst : ProgramLocation cls) :
    scheduledOrigin phases dst = dst ∨
      ∃ p ∈ phases, ∃ a ∈ p.assignments, a.src = scheduledOrigin phases dst := by
  induction phases with
  | nil => exact Or.inl rfl
  | cons p ps ih =>
    change lookup p.assignments (scheduledOrigin ps dst) = dst ∨
      ∃ q ∈ p :: ps, ∃ a ∈ q.assignments, a.src = lookup p.assignments (scheduledOrigin ps dst)
    by_cases h : scheduledOrigin ps dst ∈ p.assignments.map Assignment.dst
    · obtain ⟨a, ha, _, eq⟩ := lookup_of_mem h
      exact Or.inr ⟨p, by simp, a, ha, eq⟩
    · rw [lookup_of_not_mem h]
      rcases ih with unchanged | ⟨q, hq, ha⟩
      · exact Or.inl unchanged
      · exact Or.inr ⟨q, List.mem_cons_of_mem _ hq, ha⟩

theorem compose_locations (phases : TransferSequence cls)
    (a : Assignment (ProgramLocation cls)) (h : a ∈ (compose phases).val.assignments) :
    MentionsLocation phases a.dst ∧ MentionsLocation phases a.src := by
  obtain ⟨written, originEq⟩ := composedAssignment_spec (phases := phases) h
  obtain ⟨p, hp, hd⟩ := (mem_distinctDestinations _ _).mp written
  obtain ⟨b, hb, eq⟩ := List.mem_map.mp hd
  have dest : MentionsLocation phases a.dst := ⟨p, hp, b, hb, Or.inl eq⟩
  refine ⟨dest, ?_⟩
  rw [originEq]
  rcases scheduledOrigin_source phases a.dst with unchanged | ⟨q, hq, c, hc, src⟩
  · rw [unchanged]
    exact dest
  · exact ⟨q, hq, c, hc, Or.inr src⟩

end CloverJIT
