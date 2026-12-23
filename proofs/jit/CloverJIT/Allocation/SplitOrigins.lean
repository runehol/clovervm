import CloverJIT.Allocation.SplitEntries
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

/-- Both projections of the proof list refer to the same physical storage.
    An absent move keeps the incoming storage as its own origin. -/
theorem splitEntry_origin {d : T.ProgramStorage} {move : Option (Transfer T)}
    (mem : (d, move) ∈ s.splitEntries frame p) :
    let pub := s.publish frame wf packed part done
    let h := publish_unique target laws wf packed part free done
    scheduledEffect (pub.splitSequence h p) d =
      .program ((move.map (·.src.storage)).getD d) := by
  intro pub h
  have shape := Publication.splitSequence_exact h p
  cases move with
  | none =>
    exact Publication.effect_of_unwritten shape fun _ written =>
      split_no_write wf packed part done free target laws mem written
  | some m =>
    have written : m ∈ (pub.splits.lookup p).getD [] := by
      unfold pub
      rw [← splitEntries_moves wf packed part done]
      exact List.mem_filterMap.mpr ⟨_, mem, rfl⟩
    rw [← splitEntries_destination mem]
    exact Publication.effect_of_written shape written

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
  have after : r.availableAfter p := ⟨Nat.le_of_lt start, stop, Or.inl start⟩
  have entry := splitEntries_run (frame := frame) part
    (packed.valid _ (Array.getElem_mem i.isLt)) hx loc hr after
  have ne : r.origin ≠ .incoming p := by
    intro eq
    rw [eq, Origin.start] at start
    exact Nat.lt_irrefl _ start
  rw [ite_eq_right ne] at entry
  exact splitEntry_origin target laws wf packed part free done entry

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
  have pos := (part i).run_nonempty hx r hr
  rw [inc, Origin.start] at pos
  have after : r.availableAfter p := ⟨by rw [inc]; exact Nat.le_refl _, pos, Or.inr inc⟩
  have entry := splitEntries_run (frame := frame) part
    (packed.valid _ (Array.getElem_mem i.isLt)) hx loc hr after
  rw [ite_eq_left inc] at entry
  have incoming := (part i).incoming_origin hx hr inc
  have copy : Publication.receive frame (Publication.sourceFor (s.slices i) x) x =
      Publication.move p (fromLoc.project frame) (l.project frame) := by
    simp [Publication.receive, Publication.sourceFor, incoming, source, assigned, loc]
  rw [copy, Publication.move] at entry
  split at entry
  · rename_i eq
    rw [eq]
    exact splitEntry_origin target laws wf packed part free done entry
  · exact splitEntry_origin target laws wf packed part free done entry

end Assignment
end CloverJIT.Allocation
