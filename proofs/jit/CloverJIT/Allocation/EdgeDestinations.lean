import CloverJIT.Allocation.SplitDestinations

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T} {scratch : Scratch T}

namespace Assignment

/-- Every scanned definition starts a run at its published storage. -/
theorem definition_origin (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) {t : T.AllocationType} {o : Occurrence T t}
    (mem : (⟨t, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries)
    (isDef : o.valid a → o.kind = .defn) (frame : FrameLayout T) :
    ∃ dst : ProgramLocation T t,
      (s.occurrenceAssignments frame).lookup o.anchor = some ⟨t, dst⟩ ∧
      ∃ i r, (r, dst.storage) ∈ s.bundleRuns frame i ∧
        r.origin = .definition o.anchor o.position ∧ bs[i].allocationType = t := by
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp ((part.conserved packed).mem_iff.mpr mem)
  obtain ⟨sl, hx, entries⟩ := List.mem_flatMap.mp row
  obtain ⟨u, hu, eq⟩ := List.mem_map.mp entries
  cases eq
  have valid := (packed.valid _ (Array.getElem_mem i.isLt)).occurrence_valid
    (List.mem_of_mem_drop (List.mem_of_mem_take hu))
  have defn := isDef valid
  obtain ⟨loc, assigned⟩ := Option.isSome_iff_exists.mp (complete_iff.mp done i sl hx)
  have hit := lookup_occurrence done part packed hx hu assigned frame
  refine ⟨_, hit, ?_⟩
  rw [← SliceEntry.fst_entries (s.slices i)] at hx
  obtain ⟨⟨x, out⟩, pair, eq⟩ := List.mem_map.mp hx
  change x = sl at eq
  subst x
  have origin : Origin.definition u.anchor u.position ∈
      (sl.runs bs[i].occurrences out).map Run.origin := by
    rw [(part i).origins pair]
    exact List.mem_append_right _ (List.mem_filterMap.mpr
      ⟨u, hu, by simp [Occurrence.definitionOrigin, defn]⟩)
  obtain ⟨run, hr, eq⟩ := List.mem_map.mp origin
  exact ⟨i, run, mem_bundleRuns pair assigned hr, eq, rfl⟩

/-- A result endpoint in the scan is a definition. Its published location
    identifies the run beginning at the scanned position. -/
theorem result_origin (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) {id : InstructionId}
    {t : T.AllocationType} {p : Position} (found : scan.endpoint (.result id) = some (p, t))
    (frame : FrameLayout T) :
    ∃ dst : ProgramLocation T t,
      (s.occurrenceAssignments frame).lookup (.result id) = some ⟨t, dst⟩ ∧
      (.definition (.result id) p, dst.storage) ∈ s.assignedOrigins frame := by
  obtain ⟨o, anchor, rfl, mem⟩ := scan.endpoint_entry found
  rw [← anchor]
  obtain ⟨dst, hit, i, r, hr, org, _⟩ :=
    definition_origin packed part done mem (by simp [Occurrence.valid, anchor]) frame
  exact ⟨dst, hit, mem_assignedOrigins_iff.mpr ⟨i, r, hr, org⟩⟩

end Assignment

namespace Publication

/-- Recover the scanned binding and the destination origin together.
    An identity still reserves its parameter destination. -/
private theorem edge_origin (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) {c : Connection} (hc : c ∈ scan.connections)
    {e : BlockEdgeId} {m : Transfer T}
    (binding : edgeTransfer (s.occurrenceAssignments frame) c = some (e, m)) :
    ∃ arg param p q t, c = .blockEdge e arg param ∧
      scan.endpoint (.edgeArgument e arg) = some (p, t) ∧ scan.endpoint (.result param) = some (q, t) ∧
      (.definition (.result param) q, m.dst.storage) ∈ s.assignedOrigins frame := by
  have valid := wf.2.2.1 c hc
  cases c with
  | sameAsInput => contradiction
  | blockEdge edge arg param =>
    obtain ⟨p, q, t, left, right⟩ := Connection.edge_endpoints valid
    obtain ⟨src, hsrc⟩ := Assignment.lookup_endpoint done part packed left frame
    obtain ⟨dst, hdst, origin⟩ := Assignment.result_origin packed part done right frame
    simp [edgeTransfer, hsrc, hdst] at binding
    obtain ⟨rfl, rfl⟩ := binding
    exact ⟨_, _, p, q, t, rfl, left, right, origin⟩

/-- Edges may enumerate parameters in any order. Two distinct bindings
    on one arm have distinct parameter anchors and a common entry position. -/
theorem edgeKeys_nodup (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) (unique : (s.originKeys frame).Nodup) :
    ((scan.connections.filterMap (edgeTransfer (s.occurrenceAssignments frame))).map
      destinationKey).Nodup := by
  have bindings := wf.2.2.2.1
  rw [LiveRangeScan.edgeBindings, List.pairwise_filterMap] at bindings
  rw [List.Nodup, List.pairwise_map, List.pairwise_filterMap]
  apply bindings.imp_of_mem
  rintro x y hx hy pair ⟨e, m⟩ left ⟨f, n⟩ right eq
  obtain ⟨rfl, same⟩ := Prod.mk.inj eq
  obtain ⟨arg, param, p, q, t, rfl, ha, hp, om⟩ := edge_origin wf packed part done hx left
  obtain ⟨arg', param', p', q', u, rfl, ha', hp', on'⟩ := edge_origin wf packed part done hy right
  have compat := pair ⟨e, .edgeArgument e arg, .result param, p, q⟩ (by simp [ha, hp])
    ⟨e, .edgeArgument e arg', .result param', p', q'⟩ (by simp [ha', hp'])
  simp only [EdgeBinding.compatible, ne_eq, not_true_eq_false, false_or] at compat
  rw [same, compat.2.2.2] at om
  exact compat.2.1 (Assignment.definitionAnchor_eq unique om on')

end Publication

theorem Assignment.edge_destinations (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned)
    (free : s.ConflictFree a) (done : s.Complete) :
    ∀ row ∈ (s.publish frame wf packed part done).edges, (row.2.map (·.dst.storage)).Nodup := by
  apply Publication.group_destinations
  have unique := Publication.edgeKeys_nodup wf packed part done
    (originKeys_nodup part free packed.valid target laws)
  unfold Publication.edgeMove
  rw [← List.filter_filterMap]
  exact unique.sublist (List.filter_sublist.map _)

end CloverJIT.Allocation
