import CloverJIT.TransferEffect

namespace CloverJIT

variable {cls : RegisterClass}

/-- A resolver input has unique destinations and no identity assignments. -/
abbrev NormalizedTransfer (cls : RegisterClass) :=
  { ts : ParallelTransfer cls // ∀ t ∈ ts.assignments, t.dst ≠ t.src }

/-- Keep first appearances, even if a later phase temporarily restores a destination. -/
def distinctDestinations (phases : TransferSequence cls) : List (ProgramLocation cls) :=
  (phases.flatMap fun p => p.assignments.map Assignment.dst).eraseDups

def composedAssignments (phases : TransferSequence cls) : Provenance (ProgramLocation cls) :=
  (distinctDestinations phases).filterMap fun dst =>
    let src := scheduledOrigin phases dst
    if dst = src then none else some ⟨dst, src⟩

private theorem nodup_eraseDups {α : Type} [DecidableEq α] (xs : List α) :
    xs.eraseDups.Nodup := by
  cases xs with
  | nil => simp
  | cons x xs =>
    rw [List.eraseDups_cons, List.nodup_cons]
    exact ⟨by simp [List.mem_eraseDups], nodup_eraseDups _⟩
termination_by xs.length
decreasing_by
  exact Nat.lt_succ_of_le (List.length_filter_le _ _)

theorem distinctDestinations_nodup (phases : TransferSequence cls) :
    (distinctDestinations phases).Nodup :=
  nodup_eraseDups _

/-- Dropping identities preserves the order of all surviving destinations. -/
theorem composedAssignments_destinations (phases : TransferSequence cls) :
    (composedAssignments phases).map Assignment.dst =
      (distinctDestinations phases).filter fun dst => decide (dst ≠ scheduledOrigin phases dst) := by
  rw [composedAssignments, List.map_filterMap, ← List.filterMap_eq_filter]
  congr 1
  funext dst
  dsimp only [Option.guard]
  by_cases h : dst = scheduledOrigin phases dst
  · simp [← h]
  · simp [h]

theorem composedAssignments_noIdentity (phases : TransferSequence cls) :
    ∀ t ∈ composedAssignments phases, t.dst ≠ t.src := by
  intro t ht
  obtain ⟨dst, _, h⟩ := List.mem_filterMap.mp ht
  dsimp only at h
  split at h
  · contradiction
  · cases h
    assumption

/-- Collapse all phases into one simultaneous transfer of their final origins. -/
def compose (phases : TransferSequence cls) : NormalizedTransfer cls :=
  ⟨⟨composedAssignments phases, by
    rw [composedAssignments_destinations]
    exact List.Pairwise.filter _ (distinctDestinations_nodup phases)⟩,
    composedAssignments_noIdentity phases⟩

end CloverJIT
