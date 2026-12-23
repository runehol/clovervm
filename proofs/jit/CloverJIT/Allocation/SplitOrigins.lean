import CloverJIT.Allocation.PublishedSequences
import CloverJIT.Allocation.RunSuppliers
import CloverJIT.CompositionProofs

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {p : Position}

namespace Publication

variable {seq : Sequence T} {row : Option (List (Transfer T))}

/-- A populated lookup supplies one parallel phase. Its reads all see the
    incoming state, even if another move overwrites the source. -/
theorem effect_of_written (shape : seq.map ParallelTransfer.assignments = row.toList)
    {m : Transfer T} (mem : m ∈ row.getD []) :
    scheduledEffect seq m.dst.storage = .program m.src.storage := by
  cases row with
  | none => contradiction
  | some moves =>
    obtain ⟨phase, rfl, rfl⟩ := List.map_eq_singleton_iff.mp shape
    exact scheduledEffect_of_mem mem

/-- Includes a missing lookup and any storage omitted by a populated one. -/
theorem effect_of_unwritten (shape : seq.map ParallelTransfer.assignments = row.toList)
    {d : T.ProgramStorage} (miss : ∀ m ∈ row.getD [], m.dst.storage ≠ d) :
    scheduledEffect seq d = .program d := by
  apply origin_of_not_written
  rintro _ hp _ ha
  obtain ⟨phase, h, rfl⟩ := List.mem_map.mp hp
  obtain ⟨m, hm, rfl⟩ := List.mem_map.mp ha
  have selected := List.mem_map_of_mem (f := ParallelTransfer.assignments) h
  rw [shape] at selected
  cases row with
  | none => contradiction
  | some moves =>
    have eq : phase.assignments = moves := List.mem_singleton.mp selected
    exact fun e => miss m (eq ▸ hm) (AnyStorage.program.inj e)

end Publication

namespace Assignment

variable (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
  (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
  (part : s.Partitioned) (free : s.ConflictFree a) (done : s.Complete)

/-- Look up a published move directly in the final partition. -/
theorem mem_split_iff {m : Transfer T} :
    m ∈ ((s.publish frame wf packed part done).splits.lookup p).getD [] ↔
      ∃ i x out,
        (x, out) ∈ Slice.withOutgoing (s.slices i) ∧
        Publication.receive frame (Publication.sourceFor (s.slices i) x) x = some (p, m) := by
  rw [publish_splits, Publication.group_lookup_getD]
  constructor
  · intro mem
    obtain ⟨⟨q, t⟩, row, eq⟩ := List.mem_filterMap.mp mem
    simp at eq
    obtain ⟨rfl, rfl⟩ := eq
    obtain ⟨i, _, hit⟩ := List.mem_flatMap.mp row
    obtain ⟨x, hx, copy⟩ := List.mem_filterMap.mp hit
    rw [← SliceEntry.fst_entries (s.slices i)] at hx
    obtain ⟨⟨y, out⟩, pair, rfl⟩ := List.mem_map.mp hx
    exact ⟨i, y, out, pair, copy⟩
  · rintro ⟨i, x, out, hx, copy⟩
    refine List.mem_filterMap.mpr ⟨(p, m), List.mem_flatMap.mpr ⟨i, List.mem_finRange _,
      List.mem_filterMap.mpr ⟨x, ((part i).member_endpoints hx).1, copy⟩⟩, by simp⟩

/-- Every actual write starts a receiving run and changes storage. The
    projected source is determined by the bundle and the position. -/
private theorem split_writer {m : Transfer T}
    (written : m ∈ ((s.publish frame wf packed part done).splits.lookup p).getD []) :
    ∃ i x out l r src fromLoc,
      (x, out) ∈ Slice.withOutgoing (s.slices i) ∧ x.location = some l ∧
      r ∈ x.runs bs[i].occurrences out ∧ r.origin = .incoming p ∧
      (l.project frame).storage = m.dst.storage ∧
      Slice.sources (s.slices i) p = [src] ∧ src.location = some fromLoc ∧
      (fromLoc.project frame).storage ≠ m.dst.storage ∧
      m.src.storage = (fromLoc.project frame).storage ∧ m.ty = bs[i].allocationType := by
  obtain ⟨i, x, out, hx, hit⟩ := (mem_split_iff wf packed part done).mp written
  cases inc : x.incoming with
  | none => simp [Publication.receive, inc] at hit
  | some q =>
    obtain ⟨src, left, right, source, _, assigned, loc, copy⟩ :=
      Publication.split_binding (part i) (packed.valid _ (Array.getElem_mem i.isLt))
        (complete_iff.mp done i) ((part i).member_endpoints hx).1 inc frame
    rw [copy, Publication.move] at hit
    split at hit
    · contradiction
    · rename_i ne
      cases hit
      obtain ⟨r, head, org⟩ := (part i).first_incoming hx inc
      exact ⟨i, x, out, right, r, src, left, hx, loc, List.mem_of_mem_head? head,
        org, rfl, source, assigned, ne, rfl, rfl⟩

/-- Every emitted split reads the final source run before the parallel phase.
    The transfer and the run take their type from the same bundle. -/
theorem split_read {σ : Typing T} {m : Transfer T}
    (before : s.Agrees frame (bundleType bs) σ (Run.availableBefore p))
    (written : m ∈ ((s.publish frame wf packed part done).splits.lookup p).getD []) :
    σ (.program m.src.storage) = some m.ty := by
  obtain ⟨i, x, out, _, r, src, l, hx, _, hr, org, _, source, loc, _, storage, ty⟩ :=
    split_writer wf packed part done written
  have inc := (part i).incoming_origin hx hr org
  obtain ⟨other, last, k, q, sources, mem, hl, available, supply, _⟩ :=
    (part i).split_suppliers (packed.valid _ (Array.getElem_mem i.isLt))
      ((part i).member_endpoints hx).1 inc
  cases List.singleton_inj.mp (source.symm.trans sources)
  rw [storage, ty]
  exact before i src _ mem l loc last (List.mem_of_getLast? hl) available k q supply

variable {i : Fin bs.size} {x : Slice T bs[i].allocationType} {out : Option Position}
  {l : Location T bs[i].allocationType} {r : Run}

/-- An interval crossing the boundary keeps its incoming storage. -/
theorem continuing_origin (hx : (x, out) ∈ Slice.withOutgoing (s.slices i))
    (loc : x.location = some l) (hr : r ∈ x.runs bs[i].occurrences out)
    (start : r.origin.start < p) (stop : p < r.stop) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    scheduledEffect (pub.splitSequence h p) (l.project frame).storage =
      .program (l.project frame).storage := by
  intro pub h
  apply Publication.effect_of_unwritten (Publication.splitSequence_exact h p)
  intro m written eq
  obtain ⟨j, y, other, toLoc, t, _, _, hy, ly, ht, org, dst, _⟩ :=
    split_writer wf packed part done written
  have writer := mem_assignedRuns (frame := frame) hy ly ht
  rw [dst, eq] at writer
  have pos := (part j).run_nonempty hy t ht
  rw [org, Origin.start] at pos
  have same := occupyingRun_eq part free packed.valid target laws (p := p)
    (mem_assignedRuns hx loc hr) writer ⟨Nat.le_of_lt start, stop⟩
    ⟨by simp [Run.interval, org, Origin.start], pos⟩
  rw [same, org, Origin.start] at start
  exact Nat.lt_irrefl _ start

/-- The unique source identified by split_suppliers also gives the physical
    origin of every receipt, including an identity omitted by publication. -/
theorem receiving_origin (hx : (x, out) ∈ Slice.withOutgoing (s.slices i))
    (loc : x.location = some l) (hr : r ∈ x.runs bs[i].occurrences out)
    (inc : r.origin = .incoming p)
    {src : Slice T bs[i].allocationType} {fromLoc : Location T bs[i].allocationType}
    (source : Slice.sources (s.slices i) p = [src]) (assigned : src.location = some fromLoc) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    scheduledEffect (pub.splitSequence h p) (l.project frame).storage =
      .program (fromLoc.project frame).storage := by
  intro pub h
  have incoming := (part i).incoming_origin hx hr inc
  by_cases identity : (fromLoc.project frame).storage = (l.project frame).storage
  · rw [identity]
    apply Publication.effect_of_unwritten (Publication.splitSequence_exact h p)
    intro m written eq
    obtain ⟨j, y, other, toLoc, t, src', fromLoc', hy, ly, ht, org, dst, source', assigned', ne, _⟩ :=
      split_writer wf packed part done written
    have owner := originKey_owner (originKeys_nodup part free packed.valid target laws)
      (mem_bundleRuns hx loc hr) (mem_bundleRuns hy ly ht) (by rw [inc, org]) (dst.trans eq).symm
    subst j
    cases List.singleton_inj.mp (source.symm.trans source')
    cases Option.some.inj (assigned.symm.trans assigned')
    exact ne (identity.trans eq.symm)
  · have written : (⟨_, l.project frame, fromLoc.project frame⟩ : Transfer T) ∈
        (pub.splits.lookup p).getD [] := by
      apply (mem_split_iff wf packed part done).mpr
      exact ⟨i, x, out, hx, by simp [Publication.receive, Publication.sourceFor, incoming,
        source, assigned, loc, Publication.move, identity]⟩
    exact Publication.effect_of_written (Publication.splitSequence_exact h p) written

end Assignment
end CloverJIT.Allocation
