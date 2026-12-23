import CloverJIT.Allocation.OriginKeys
import CloverJIT.Allocation.PublicationProofs

namespace CloverJIT.Allocation

variable {T : Target} {K : Type} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T} {scratch : Scratch T}

namespace Publication

def destinationKey (entry : K × Transfer T) : K × T.ProgramStorage :=
  (entry.1, entry.2.dst.storage)

/-- Selecting one group fixes the key. Any duplicate destination would
    therefore duplicate the entire keyed destination before grouping. -/
theorem group_destinations [DecidableEq K] {moves : List (K × Transfer T)}
    (unique : (moves.map destinationKey).Nodup) :
    ∀ row ∈ group moves, (row.2.map (·.dst.storage)).Nodup := by
  intro row mem
  obtain ⟨k, _, rfl⟩ := List.mem_map.mp mem
  unfold List.Nodup at unique ⊢
  rw [List.pairwise_map] at unique
  rw [List.pairwise_map]
  apply List.Pairwise.filterMap _ _ unique
  rintro ⟨i, x⟩ ⟨j, y⟩ ne m hm n hn eq
  by_cases hi : k = i
  · by_cases hj : k = j
    · subst i j
      simp at hm hn
      subst m n
      exact ne (Prod.ext rfl eq)
    · simp [hj] at hn
  · simp [hi] at hm

/-- Each input contributes at most one selected key. Keeping the per-entry
    lists separate here prevents two inputs from claiming the same witness. -/
private theorem select_sublist {A B C : Type} {xs : List A}
    {select : A → Option C} {owner : A → Option B} {keys : B → List C}
    (witness : ∀ x ∈ xs, ∀ k, select x = some k → ∃ y, owner x = some y ∧ k ∈ keys y) :
    (xs.filterMap select).Sublist ((xs.filterMap owner).flatMap keys) := by
  induction xs with
  | nil => exact .slnil
  | cons x xs ih =>
    obtain ⟨head, tail⟩ := List.forall_mem_cons.mp witness
    have rest := ih tail
    cases eq : select x with
    | none =>
      cases loc : owner x with
      | none => simpa [eq, loc] using rest
      | some y =>
        simpa [eq, loc] using (List.nil_sublist (keys y)).append rest
    | some k =>
      obtain ⟨y, loc, mem⟩ := head k eq
      simpa [eq, loc] using (List.singleton_sublist.mpr mem).append rest

private theorem flatMap_sublist {A B : Type} {xs : List A} {f g : A → List B}
    (each : ∀ x ∈ xs, (f x).Sublist (g x)) :
    (xs.flatMap f).Sublist (xs.flatMap g) := by
  induction xs with
  | nil => exact .slnil
  | cons x xs ih =>
    obtain ⟨head, tail⟩ := List.forall_mem_cons.mp each
    exact head.append (ih tail)

end Publication

open Publication

/-- The split scan selects at most one origin from each assigned slice,
    in the order used by occupants. An identity contributes no key. -/
theorem Assignment.splitKeys_sublist (part : s.Partitioned)
    (wf : ∀ b ∈ bs, WellFormedBundle a b) (done : s.Complete) (frame : FrameLayout T) :
    (((List.finRange bs.size).flatMap fun i =>
      splitMoves frame (s.slices i)).map destinationKey).Sublist (s.originKeys frame) := by
  rw [List.map_flatMap, originKeys, occupants, List.flatMap_assoc]
  apply Publication.flatMap_sublist
  intro i _
  have valid := part i
  have bundle := wf _ (Array.getElem_mem i.isLt)
  rw [splitMoves_eq valid bundle, List.map_filterMap]
  conv =>
    lhs
    arg 2
    rw [← SliceEntry.fst_entries (s.slices i)]
  rw [List.filterMap_map]
  apply Publication.select_sublist
  rintro ⟨x, out⟩ mem key eq
  have hx : x ∈ s.slices i :=
    (SliceEntry.fst_entries (s.slices i)) ▸ List.mem_map_of_mem (f := Prod.fst) mem
  change (receive frame (sourceFor (s.slices i) x) x).map destinationKey = some key at eq
  cases inc : x.incoming with
  | none => simp [receive, inc] at eq
  | some p =>
    obtain ⟨_, l, r, _, _, _, assigned, copy⟩ :=
      split_binding valid bundle (complete_iff.mp done i) hx inc frame
    rw [copy, move] at eq
    split at eq
    · contradiction
    · cases eq
      refine ⟨⟨_, r, x.coverage bs[i].occurrences out⟩, by simp [assigned], ?_⟩
      have incoming : Origin.incoming p ∈ (x.runs bs[i].occurrences out).map Run.origin := by
        rw [valid.origins mem]
        simp [inc]
      obtain ⟨run, hr, origin⟩ := List.mem_map.mp incoming
      exact List.mem_map.mpr ⟨run.interval, List.mem_map_of_mem hr,
        Prod.ext (congrArg Origin.start origin) rfl⟩

theorem Assignment.split_destinations (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned)
    (free : s.ConflictFree a) (done : s.Complete) :
    ∀ row ∈ (s.publish frame wf packed part done).splits, (row.2.map (·.dst.storage)).Nodup := by
  apply group_destinations
  exact (originKeys_nodup part free packed.valid target laws).sublist
    (splitKeys_sublist part packed.valid done frame)

end CloverJIT.Allocation
