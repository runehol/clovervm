import CloverJIT.Allocation.EntryAgreement

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T}

/-- The first occurrence of each well-formed range is its only definition.
    Split destinations never introduce new definition anchors. -/
def Publication.definitionWrites (pub : Publication T) (scan : LiveRangeScan T)
    (p : Position) : List (AnyStorage T × OccurrenceAnchor) :=
  scan.liveRanges.filterMap fun r => do
    let d ← r.occurrences.head?
    if d.position = p then
      let loc ← pub.occurrences.lookup d.anchor
      return (.program loc.2.storage, d.anchor)
    else none

/-- Update provenance after the uses at p have read their locations. -/
def Publication.applyDefinitions (writes : List (AnyStorage T × OccurrenceAnchor))
    (before : AnyStorage T → Option OccurrenceAnchor) (loc : AnyStorage T) :=
  match writes.lookup loc with
  | some k => some k
  | none => before loc

private theorem scanned_head (wf : WellFormed a scan) {e : Entry T}
    (mem : e ∈ scan.liveRanges.flatMap LiveRange.entries) (kind : e.snd.kind = .defn) :
    ∃ r ∈ scan.liveRanges, ∃ u, r.occurrences.head? = some u ∧
      u.anchor = e.snd.anchor ∧ u.position = e.snd.position := by
  obtain ⟨r, hr, entries⟩ := List.mem_flatMap.mp mem
  obtain ⟨u, hu, rfl⟩ := List.mem_map.mp entries
  obtain ⟨first, uses, os, _, _, _, rest, _⟩ := (wf.1 _ hr).decompose
  rw [os] at hu
  rcases List.mem_cons.mp hu with rfl | tail
  · exact ⟨r, hr, u, by simp [os], rfl, rfl⟩
  · exact absurd ((rest _ tail).1.symm.trans kind) (by decide)

namespace Assignment

theorem mem_definitionWrites_iff (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) {p : Position} {loc : AnyStorage T}
    {k : OccurrenceAnchor} :
    (loc, k) ∈ (s.publish frame wf packed part done).definitionWrites scan p ↔
      ∃ d, loc = .program d ∧ (.definition k p, d) ∈ s.assignedOrigins frame := by
  rw [Publication.definitionWrites, List.mem_filterMap]
  constructor
  · rintro ⟨r, hr, hit⟩
    obtain ⟨o, uses, os, defn, _⟩ := (wf.1 _ hr).decompose
    have mem : (⟨r.allocationType, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries :=
      List.mem_flatMap.mpr ⟨r, hr, List.mem_map.mpr ⟨o, by simp [os], rfl⟩⟩
    obtain ⟨dst, lookup, org⟩ := definition_origin packed part done mem (fun _ => defn) frame
    simp [publish, os, lookup] at hit
    obtain ⟨rfl, rfl, rfl⟩ := hit
    exact ⟨_, rfl, org⟩
  · rintro ⟨d, rfl, origin⟩
    obtain ⟨i, r, mem, org⟩ := mem_assignedOrigins_iff.mp origin
    obtain ⟨⟨x, out⟩, pair, runs⟩ := List.mem_flatMap.mp mem
    cases assigned : x.location with
    | none => simp [assigned] at runs
    | some l =>
      simp only [assigned] at runs
      obtain ⟨run, hr, eq⟩ := List.mem_map.mp runs
      obtain ⟨rfl, rfl⟩ := Prod.mk.inj eq
      obtain ⟨o, ho, kind, rfl, rfl⟩ := selected_definition part pair hr org
      have hx := ((part i).member_endpoints pair).1
      have lookup := lookup_occurrence done part packed hx ho assigned frame
      have entry : (⟨bs[i].allocationType, o⟩ : Entry T) ∈ s.ownedEntries :=
        List.mem_flatMap.mpr ⟨i, List.mem_finRange _, List.mem_flatMap.mpr
          ⟨x, hx, List.mem_map.mpr ⟨o, ho, rfl⟩⟩⟩
      obtain ⟨range, hm, u, head, anchor, pos⟩ :=
        scanned_head wf ((part.conserved packed).mem_iff.mp entry) kind
      exact ⟨range, hm, by simp [publish, head, anchor, pos, lookup]⟩

/-- The scan and the published map determine the definition step independently
    of the assignment that produced the map. -/
theorem published_definitionsApplied (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) (unique : (s.originKeys frame).Nodup)
    (p : Position) (before : AnyStorage T → Option OccurrenceAnchor) :
    s.DefinitionsApplied frame p (fun _ k => some k) before
      (Publication.applyDefinitions
        ((s.publish frame wf packed part done).definitionWrites scan p) before) := by
  let writes := (s.publish frame wf packed part done).definitionWrites scan p
  have hit {loc k} (h : writes.lookup loc = some k) :
      ∃ d, loc = .program d ∧ (.definition k p, d) ∈ s.assignedOrigins frame := by
    obtain ⟨pre, post, eq, _⟩ := List.lookup_eq_some_iff.mp h
    apply (mem_definitionWrites_iff wf packed part done).mp
    change (loc, k) ∈ writes
    simp [eq]
  constructor
  · intro i r d k mem org
    have origin := mem_assignedOrigins_iff.mpr ⟨i, r, mem, org⟩
    change Publication.applyDefinitions writes before (.program d) = some k
    unfold Publication.applyDefinitions
    cases h : writes.lookup (.program d) with
    | none =>
      have present := (mem_definitionWrites_iff wf packed part done).mpr ⟨d, rfl, origin⟩
      have ne := List.lookup_eq_none_iff.mp h _ present
      simp at ne
    | some key =>
      obtain ⟨e, eq, other⟩ := hit h
      cases AnyStorage.program.inj eq
      rw [definitionAnchor_eq unique other origin]
  · intro loc miss
    change Publication.applyDefinitions writes before loc = before loc
    unfold Publication.applyDefinitions
    cases h : writes.lookup loc with
    | none => rfl
    | some key =>
      obtain ⟨d, eq, org⟩ := hit h
      exact (miss key d org eq).elim

end Assignment
end CloverJIT.Allocation
