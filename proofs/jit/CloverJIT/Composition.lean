import CloverJIT.Transfer

namespace CloverJIT

variable {T : Target} {ty : T.AllocationType}

/-- Match the allocation type and storage, but keep the source access itself.
    Only one assignment in a parallel phase can supply the queried value. -/
def typedLookup (p : ParallelTransfer T) (dst : ProgramLocation T ty) : ProgramLocation T ty :=
  (p.assignments.findSome? fun a =>
    if h : a.ty = ty then
      if a.dst.storage = dst.storage then some (h ▸ a.src) else none
    else none).getD dst

def typedOrigin (s : Sequence T) (dst : ProgramLocation T ty) : ProgramLocation T ty :=
  s.foldr typedLookup dst

abbrev NormalizedTransfer (T : Target) :=
  { p : ParallelTransfer T // ∀ a ∈ p.assignments, a.dst.storage ≠ a.src.storage }

/-- First appearance fixes the order, even when a later phase restores a cell. -/
def distinctDestinations (s : Sequence T) : List T.ProgramStorage :=
  (s.flatMap fun p => p.assignments.map (·.dst.storage)).eraseDups

/-- The last writer supplies the outgoing type and destination metadata. -/
def lastWriter (s : Sequence T) (dst : T.ProgramStorage) : Option (Transfer T) :=
  s.findSomeRev? fun p => p.assignments.find? (fun a => decide (a.dst.storage = dst))

def composeAt (s : Sequence T) (dst : T.ProgramStorage) : Option (Transfer T) := do
  let writer ← lastWriter s dst
  let src := typedOrigin s writer.dst
  if writer.dst.storage = src.storage then none else some ⟨writer.ty, writer.dst, src⟩

def composedAssignments (s : Sequence T) : List (Transfer T) :=
  (distinctDestinations s).filterMap (composeAt s)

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

theorem distinctDestinations_nodup (s : Sequence T) : (distinctDestinations s).Nodup :=
  nodup_eraseDups _

theorem lastWriter_storage {s : Sequence T} {dst : T.ProgramStorage} {a : Transfer T}
    (h : lastWriter s dst = some a) : a.dst.storage = dst := by
  rw [lastWriter, List.findSomeRev?_eq_findSome?_reverse] at h
  obtain ⟨_, _, _, _, hit, _⟩ := List.findSome?_eq_some_iff.mp h
  have eq := List.find?_some hit
  exact of_decide_eq_true eq

theorem composeAt_storage {s : Sequence T} {dst : T.ProgramStorage} {a : Transfer T}
    (h : composeAt s dst = some a) :
    a.dst.storage = dst ∧ a.dst.storage ≠ a.src.storage := by
  obtain ⟨writer, found, result⟩ := Option.bind_eq_some_iff.mp h
  dsimp only at result
  split at result
  · contradiction
  · cases result
    exact ⟨lastWriter_storage (a := writer) found, by assumption⟩

/-- Dropping identities preserves the first-write order of surviving destinations. -/
theorem composedAssignments_destinations (s : Sequence T) :
    (composedAssignments s).map (·.dst.storage) =
      (distinctDestinations s).filter fun dst => (composeAt s dst).isSome := by
  rw [composedAssignments, List.map_filterMap, ← List.filterMap_eq_filter]
  congr 1
  funext dst
  cases h : composeAt s dst with
  | none => simp [Option.guard, h]
  | some a => simp [Option.guard, h, (composeAt_storage h).1]

theorem composedAssignments_noIdentity (s : Sequence T) :
    ∀ a ∈ composedAssignments s, a.dst.storage ≠ a.src.storage := by
  intro a ha
  obtain ⟨_, _, h⟩ := List.mem_filterMap.mp ha
  exact (composeAt_storage h).2

def compose (s : Sequence T) : NormalizedTransfer T :=
  ⟨⟨composedAssignments s, by
    rw [composedAssignments_destinations]
    exact List.Pairwise.filter _ (distinctDestinations_nodup s)⟩,
    composedAssignments_noIdentity s⟩

end CloverJIT
