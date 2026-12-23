import CloverJIT.Allocation.SplitDestinations

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T} {scratch : Scratch T}

namespace Assignment

/-- Retain the origin of each interval while identifying the definition
    reached by an edge. The order and multiplicity are those of originKeys. -/
def assignedOrigins (s : Assignment bs) (frame : FrameLayout T) :
    List (Origin × T.ProgramStorage) :=
  (List.finRange bs.size).flatMap fun i =>
    (Slice.withOutgoing (s.slices i)).flatMap fun (sl, out) =>
      match sl.location with
      | none => []
      | some loc => (sl.runs bs[i].occurrences out).map fun r =>
          (r.origin, (loc.project frame).storage)

theorem assignedOrigins_keys (s : Assignment bs) (frame : FrameLayout T) :
    ((s.assignedOrigins frame).map fun x => (x.1.start, x.2)) = s.originKeys frame := by
  rw [assignedOrigins, List.map_flatMap, originKeys, occupants, List.flatMap_assoc]
  apply congrArg List.flatten
  apply List.map_congr_left
  intro i _
  induction Slice.withOutgoing (s.slices i) with
  | nil => rfl
  | cons entry xs ih =>
    obtain ⟨sl, out⟩ := entry
    rw [List.flatMap_cons, List.map_append, ih]
    cases e : sl.location <;>
      simp [e, Occupant.originKeys, Slice.coverage, Run.interval, List.map_map, Function.comp_def]

private theorem same_key {A B : Type} {xs : List A} {key : A → B} {x y : A}
    (unique : (xs.map key).Nodup) (hx : x ∈ xs) (hy : y ∈ xs) (eq : key x = key y) :
    x = y := by
  obtain ⟨i, hi, rfl⟩ := List.getElem_of_mem hx
  obtain ⟨j, hj, rfl⟩ := List.getElem_of_mem hy
  have ne := List.pairwise_iff_getElem.mp (List.pairwise_map.mp unique)
  rcases Nat.lt_trichotomy i j with lt | rfl | gt
  · exact (ne i j hi hj lt eq).elim
  · rfl
  · exact (ne j i hj hi gt eq.symm).elim

/-- The definition anchor is determined by the start and projected storage. -/
theorem definitionAnchor_eq (unique : (s.originKeys frame).Nodup)
    {x y : OccurrenceAnchor} {p : Position} {loc : T.ProgramStorage}
    (hx : (.definition x p, loc) ∈ s.assignedOrigins frame)
    (hy : (.definition y p, loc) ∈ s.assignedOrigins frame) : x = y := by
  rw [← assignedOrigins_keys] at unique
  have eq := same_key unique hx hy rfl
  exact (Origin.definition.inj (Prod.mk.inj eq).1).1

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
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp ((part.conserved packed).mem_iff.mpr mem)
  obtain ⟨sl, hx, entries⟩ := List.mem_flatMap.mp row
  obtain ⟨u, hu, eq⟩ := List.mem_map.mp entries
  cases eq
  have valid := (packed.valid _ (Array.getElem_mem i.isLt)).occurrence_valid
    (List.mem_of_mem_drop (List.mem_of_mem_take hu))
  simp [Occurrence.valid, anchor] at valid
  have defn := valid.2
  obtain ⟨loc, assigned⟩ := Option.isSome_iff_exists.mp (complete_iff.mp done i sl hx)
  have hit := lookup_occurrence done part packed hx hu assigned frame
  rw [anchor] at hit
  refine ⟨_, hit, List.mem_flatMap.mpr ⟨i, List.mem_finRange _, ?_⟩⟩
  rw [← SliceEntry.fst_entries (s.slices i)] at hx
  obtain ⟨⟨x, out⟩, pair, eq⟩ := List.mem_map.mp hx
  change x = sl at eq
  subst x
  have origin : Origin.definition (.result id) u.position ∈
      (sl.runs bs[i].occurrences out).map Run.origin := by
    rw [(part i).origins pair]
    exact List.mem_append_right _ (List.mem_filterMap.mpr
      ⟨u, hu, by simp [Occurrence.definitionOrigin, defn, anchor]⟩)
  obtain ⟨run, hr, eq⟩ := List.mem_map.mp origin
  refine List.mem_flatMap.mpr ⟨(sl, out), pair, ?_⟩
  simp only [assigned]
  exact List.mem_map.mpr ⟨run, hr, by rw [eq]⟩

end Assignment

namespace Publication

/-- Recover the scanned binding and the destination origin together.
    An emitted move always comes from a block edge, never SameAsInput. -/
private theorem edge_origin (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) {c : Connection} (hc : c ∈ scan.connections)
    {e : BlockEdgeId} {m : Transfer T}
    (emit : edgeMove (s.occurrenceAssignments frame) c = some (e, m)) :
    ∃ arg param p q t, c = .blockEdge e arg param ∧
      scan.endpoint arg = some (p, t) ∧ scan.endpoint param = some (q, t) ∧
      (.definition param q, m.dst.storage) ∈ s.assignedOrigins frame := by
  have valid := wf.2.2.1 c hc
  cases c with
  | sameAsInput => contradiction
  | blockEdge edge arg param =>
    obtain ⟨id, p, q, t, rfl, left, right⟩ := Connection.edge_endpoints valid
    obtain ⟨src, hsrc⟩ := Assignment.lookup_endpoint done part packed left frame
    obtain ⟨dst, hdst, origin⟩ := Assignment.result_origin packed part done right frame
    have copy : move edge src dst = some (e, m) := by
      simpa [edgeMove, hsrc, hdst] using emit
    unfold move at copy
    split at copy
    · contradiction
    · cases copy
      exact ⟨_, _, p, q, t, rfl, left, right, origin⟩

/-- Edges may enumerate parameters in any order. Two distinct bindings
    on one arm have distinct parameter anchors and a common entry position. -/
theorem edgeKeys_nodup (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) (unique : (s.originKeys frame).Nodup) :
    ((scan.connections.filterMap (edgeMove (s.occurrenceAssignments frame))).map
      destinationKey).Nodup := by
  have bindings := wf.2.2.2
  rw [LiveRangeScan.edgeBindings, List.pairwise_filterMap] at bindings
  rw [List.Nodup, List.pairwise_map, List.pairwise_filterMap]
  apply bindings.imp_of_mem
  rintro x y hx hy pair ⟨e, m⟩ left ⟨f, n⟩ right eq
  obtain ⟨rfl, same⟩ := Prod.mk.inj eq
  obtain ⟨arg, param, p, q, t, rfl, ha, hp, om⟩ := edge_origin wf packed part done hx left
  obtain ⟨arg', param', p', q', u, rfl, ha', hp', on'⟩ := edge_origin wf packed part done hy right
  have compat := pair ⟨e, arg, param, p, q⟩ (by simp [ha, hp])
    ⟨e, arg', param', p', q'⟩ (by simp [ha', hp'])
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
  exact Publication.edgeKeys_nodup wf packed part done
    (originKeys_nodup part free packed.valid target laws)

end CloverJIT.Allocation
