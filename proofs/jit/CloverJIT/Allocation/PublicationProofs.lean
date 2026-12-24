import CloverJIT.Allocation.Publication
import CloverJIT.Allocation.Ownership
import CloverJIT.Allocation.StrategyProofs
import CloverJIT.Allocation.ValueFlow
namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T}
  {ty : T.AllocationType}

private theorem lookup_of_mem {K V : Type} [DecidableEq K] {table : List (K × V)}
    {k : K} {v : V} (keys : (table.map Prod.fst).Nodup) (mem : (k, v) ∈ table) :
    table.lookup k = some v := by
  induction table with
  | nil => contradiction
  | cons pair rest ih =>
    rw [List.map_cons, List.nodup_cons] at keys
    rcases List.mem_cons.mp mem with rfl | mem
    · simp
    have ne : k ≠ pair.1 := fun eq => keys.1 (eq ▸ List.mem_map_of_mem (f := Prod.fst) mem)
    simp [List.lookup, beq_eq_false_iff_ne.mpr ne, ih keys.2 mem]

theorem Assignment.publishedAnchors (done : s.Complete) (part : s.Partitioned)
    (packed : PackingCorrect a scan bs) (frame : FrameLayout T) :
    ((s.occurrenceAssignments frame).map Prod.fst).Perm scan.anchors := by
  apply List.Perm.trans _ (part.anchors packed)
  apply List.Perm.of_eq
  simp only [occurrenceAssignments, ownedEntries, List.map_flatMap]
  apply congrArg List.flatten
  apply List.map_congr_left
  intro i _
  apply congrArg List.flatten
  apply List.map_congr_left
  intro x hx
  obtain ⟨loc, e⟩ := Option.isSome_iff_exists.mp (complete_iff.mp done i x hx)
  simp [e, Function.comp_def]

theorem Assignment.lookup_occurrence (done : s.Complete) (part : s.Partitioned)
    (packed : PackingCorrect a scan bs) {i : Fin bs.size}
    {x : Slice T bs[i].allocationType} {o : Occurrence T bs[i].allocationType}
    {loc : Location T bs[i].allocationType}
    (hx : x ∈ s.slices i) (ho : o ∈ x.selected bs[i].occurrences)
    (assigned : x.location = some loc) (frame : FrameLayout T) :
    (s.occurrenceAssignments frame).lookup o.anchor =
      some ⟨bs[i].allocationType, loc.project frame⟩ := by
  have unique := packed.unique
  rw [← part.entries_eq] at unique
  have keys := (publishedAnchors done part packed frame).trans (part.anchors packed).symm
  apply lookup_of_mem (keys.nodup_iff.mpr unique)
  refine List.mem_flatMap.mpr ⟨i, List.mem_finRange _, List.mem_flatMap.mpr ⟨x, hx, ?_⟩⟩
  simp only [assigned]
  exact List.mem_map.mpr ⟨o, ho, rfl⟩

/-- A logical spill can satisfy only AnyLocation. Its projected stack
    access has the same allocation type. Physical assignments are unchanged. -/
private theorem accepts_project {req : LocationRequirement T ty} {loc : Location T ty}
    (accepted : req.accepts a loc) (frame : FrameLayout T) :
    req.accepts a (.physical (loc.project frame)) := by
  cases loc with
  | physical => exact accepted
  | spill => cases req <;> simp [LocationRequirement.accepts] at *

/-- Check every scanned occurrence against the published map. The lookup
    must return the allocation type of its range as well as a legal location. -/
def Publication.LocationsLegal (pub : Publication T) (a : AllocationTarget T)
    (scan : LiveRangeScan T) : Prop :=
  ∀ r ∈ scan.liveRanges, ∀ o ∈ r.occurrences, ∃ loc : ProgramLocation T r.allocationType,
    pub.occurrences.lookup o.anchor = some ⟨r.allocationType, loc⟩ ∧
    o.requirement.accepts a (.physical loc)

theorem Assignment.published_locations_legal (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned) (legal : s.LocationsLegal a)
    (done : s.Complete) (frame : FrameLayout T) :
    (s.publish frame wf packed part done).LocationsLegal a scan := by
  suffices ∀ e ∈ s.ownedEntries, ∃ loc : ProgramLocation T e.fst,
      (s.occurrenceAssignments frame).lookup e.snd.anchor = some ⟨e.fst, loc⟩ ∧
      e.snd.requirement.accepts a (.physical loc) by
    intro r hr o ho
    exact this ⟨r.allocationType, o⟩ ((part.conserved packed).mem_iff.mpr
      (List.mem_flatMap.mpr ⟨r, hr, List.mem_map.mpr ⟨o, ho, rfl⟩⟩))
  intro e entry
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp entry
  obtain ⟨x, hx, entries⟩ := List.mem_flatMap.mp row
  obtain ⟨u, hu, rfl⟩ := List.mem_map.mp entries
  obtain ⟨loc, assigned⟩ := Option.isSome_iff_exists.mp (complete_iff.mp done i x hx)
  have accepted := legal i x hx loc (by simp [assigned])
  simp only [Slice.accepts, Bool.and_eq_true, List.all_eq_true] at accepted
  exact ⟨_, lookup_occurrence done part packed hx hu assigned frame,
    accepts_project (accepted.2 u hu) frame⟩

theorem LiveRangeScan.endpoint_entry {anchor : OccurrenceAnchor} {p : Position}
    (found : scan.endpoint anchor = some (p, ty)) :
    ∃ o : Occurrence T ty, o.anchor = anchor ∧ o.position = p ∧
      (⟨ty, o⟩ : Entry T) ∈ scan.liveRanges.flatMap LiveRange.entries := by
  obtain ⟨pre, r, post, eq, hit, _⟩ := List.findSome?_eq_some_iff.mp found
  simp only [Option.map_eq_some_iff, Prod.mk.injEq] at hit
  obtain ⟨o, get, pos, rfl⟩ := hit
  have hit := List.find?_some get
  exact ⟨o, eq_of_beq hit, pos, List.mem_flatMap.mpr
    ⟨r, by simp [eq], List.mem_map.mpr ⟨o, List.mem_of_find?_eq_some get, rfl⟩⟩⟩

theorem Assignment.lookup_endpoint (done : s.Complete) (part : s.Partitioned)
    (packed : PackingCorrect a scan bs) {anchor : OccurrenceAnchor} {p : Position}
    (found : scan.endpoint anchor = some (p, ty)) (frame : FrameLayout T) :
    ∃ loc : ProgramLocation T ty,
      (s.occurrenceAssignments frame).lookup anchor = some ⟨ty, loc⟩ := by
  obtain ⟨o, rfl, _, mem⟩ := scan.endpoint_entry found
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp ((part.conserved packed).mem_iff.mpr mem)
  obtain ⟨x, hx, entries⟩ := List.mem_flatMap.mp row
  obtain ⟨u, hu, eq⟩ := List.mem_map.mp entries
  obtain ⟨loc, e⟩ := Option.isSome_iff_exists.mp (complete_iff.mp done i x hx)
  cases eq
  exact ⟨_, lookup_occurrence done part packed hx hu e frame⟩

/-- Both endpoints of a valid edge have the same allocation type. -/
theorem Connection.edge_endpoints {e : BlockEdgeId} {arg param : OccurrenceAnchor}
    (valid : (Connection.blockEdge e arg param).valid scan = true) :
    ∃ id p q t, param = .result id ∧ scan.endpoint arg = some (p, t) ∧
      scan.endpoint param = some (q, t) := by
  cases arg <;> cases param <;> simp only [Connection.valid] at valid <;> try contradiction
  split at valid
  · rename_i p t q u left right
    simp only [Bool.and_eq_true, beq_iff_eq] at valid
    obtain ⟨⟨⟨_, rfl⟩, _⟩, _⟩ := valid
    exact ⟨_, p, q, t, rfl, left, right⟩
  · contradiction

namespace Publication

/-- A valid edge binding is resolved at its common type. This includes identities. -/
theorem edgeTransfer_binding (done : s.Complete) (part : s.Partitioned)
    (packed : PackingCorrect a scan bs) {e : BlockEdgeId} {arg param : OccurrenceAnchor}
    (valid : (Connection.blockEdge e arg param).valid scan = true) (frame : FrameLayout T) :
    let table := s.occurrenceAssignments frame
    ∃ t, ∃ src dst : ProgramLocation T t, table.lookup arg = some ⟨t, src⟩ ∧
      table.lookup param = some ⟨t, dst⟩ ∧
      edgeTransfer table (.blockEdge e arg param) = some (e, ⟨t, dst, src⟩) := by
  obtain ⟨_, _, _, _, _, left, right⟩ := Connection.edge_endpoints valid
  obtain ⟨src, hsrc⟩ := Assignment.lookup_endpoint done part packed left frame
  obtain ⟨dst, hdst⟩ := Assignment.lookup_endpoint done part packed right frame
  exact ⟨_, src, dst, hsrc, hdst, by simp [edgeTransfer, hsrc, hdst]⟩

theorem edgeMove_binding (done : s.Complete) (part : s.Partitioned)
    (packed : PackingCorrect a scan bs) {e : BlockEdgeId} {arg param : OccurrenceAnchor}
    (valid : (Connection.blockEdge e arg param).valid scan = true) (frame : FrameLayout T) :
    let table := s.occurrenceAssignments frame
    ∃ t, ∃ src dst : ProgramLocation T t, table.lookup arg = some ⟨t, src⟩ ∧
      table.lookup param = some ⟨t, dst⟩ ∧
      edgeMove table (.blockEdge e arg param) = move e src dst := by
  obtain ⟨t, src, dst, left, right, resolved⟩ := edgeTransfer_binding done part packed valid frame
  refine ⟨t, src, dst, left, right, ?_⟩
  unfold edgeMove
  rw [resolved]
  by_cases eq : src.storage = dst.storage <;> simp [Option.filter, move, eq]

variable {b : Bundle T} {ss : List (Slice T b.allocationType)}

/-- The specification can rescan the entire partition for each receipt.
    The executable scan retains just one source per bundle. -/
def sourceFor (xs : List (Slice T ty)) (x : Slice T ty) :=
  x.incoming.bind fun p => (Slice.sources xs p).head?

private theorem source_eq (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    {p : Position} {src x : Slice T b.allocationType} (hx : x ∈ ss)
    (inc : x.incoming = some p) (out : (src, some p) ∈ Slice.withOutgoing ss) :
    sourceFor ss x = some src := by
  obtain ⟨y, _, _, unique, _⟩ := h.splitSource wf hx inc
  have mem := Slice.mem_sources_iff.mpr out
  rw [unique, List.mem_singleton] at mem
  simp [sourceFor, inc, unique, mem]

private theorem scan_suffix (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (xs : List (Slice T b.allocationType)) (prior : Option (Slice T b.allocationType))
    (acc : List (Position × Transfer T))
    (sub : xs ⊆ ss) (pairs : Slice.withOutgoing xs ⊆ Slice.withOutgoing ss)
    (carry : ∀ p, xs.head?.bind Slice.incoming = some p →
      ∃ src, prior = some src ∧ (src, some p) ∈ Slice.withOutgoing ss) :
    splitMovesAux frame prior acc xs =
      acc.reverse ++ xs.filterMap (fun x => receive frame (sourceFor ss x) x) := by
  induction xs generalizing prior acc with
  | nil => simp [splitMovesAux]
  | cons x xs ih =>
    have recv : receive frame prior x = receive frame (sourceFor ss x) x := by
      cases inc : x.incoming with
      | none => simp [receive, inc]
      | some p =>
        obtain ⟨src, eq, out⟩ := carry p inc
        rw [source_eq h wf (sub List.mem_cons_self) inc out, eq]
    let out := x.outgoing (xs.head?.bind Slice.incoming)
    have rest := fun acc => ih (if out.isSome then some x else prior) acc
      (fun _ m => sub (.tail _ m)) (fun _ m => pairs (by rw [Slice.withOutgoing]; exact .tail _ m))
      (by
        intro p inc
        by_cases same : x.incoming = some p
        · simp only [out, Slice.outgoing, inc, same, ite_true, Option.isSome_none,
            Bool.false_eq_true, ite_false]
          exact carry p same
        · refine ⟨x, by simp [out, Slice.outgoing, inc, same], pairs ?_⟩
          rw [Slice.withOutgoing, inc]
          simp [Slice.outgoing, same])
    rw [splitMovesAux, List.filterMap_cons, recv]
    simp only [out] at rest
    rw [rest]
    cases receive frame (sourceFor ss x) x <;> simp

theorem splitMoves_eq (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (frame : FrameLayout T) :
    splitMoves frame ss = ss.filterMap (fun x => receive frame (sourceFor ss x) x) :=
  scan_suffix h wf ss none [] (fun _ m => m) (fun _ m => m) (by simp [h.2.2.1])

/-- Every receipt contributes the move from its unique source, unless
    their projected storage is identical. This includes empty bridges. -/
theorem split_binding (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (assigned : ∀ x ∈ ss, x.location.isSome) {x : Slice T b.allocationType}
    (hx : x ∈ ss) {p : Position} (inc : x.incoming = some p) (frame : FrameLayout T) :
    ∃ src l r, Slice.sources ss p = [src] ∧ src ∈ ss ∧
      src.location = some l ∧ x.location = some r ∧
      receive frame (sourceFor ss x) x = move p (l.project frame) (r.project frame) := by
  obtain ⟨src, _, _, unique, _⟩ := h.splitSource wf hx inc
  have hs := (h.member_endpoints (Slice.mem_sources_iff.mp
    (show src ∈ Slice.sources ss p by simp [unique]))).1
  obtain ⟨l, hl⟩ := Option.isSome_iff_exists.mp (assigned src hs)
  obtain ⟨r, hr⟩ := Option.isSome_iff_exists.mp (assigned x hx)
  exact ⟨src, l, r, unique, hs, hl, hr, by simp [receive, sourceFor, inc, unique, hl, hr]⟩

variable {K : Type} [DecidableEq K]

private theorem distinct (xs : List K) : xs.eraseDups.Nodup := by
  suffices ∀ n, xs.length ≤ n → xs.eraseDups.Nodup from this _ (Nat.le_refl _)
  intro n
  induction n generalizing xs with
  | zero => cases xs <;> simp
  | succ n ih =>
    cases xs with
    | nil => simp
    | cons x xs =>
      intro le
      rw [List.eraseDups_cons, List.nodup_cons]
      exact ⟨by simp, ih _ (Nat.le_trans (List.length_filter_le _ _) (Nat.le_of_succ_le_succ le))⟩

theorem group_keys (moves : List (K × Transfer T)) :
    ((group moves).map Prod.fst).Nodup := by
  simpa [group, Function.comp_def] using distinct (moves.map Prod.fst)

theorem group_lookup (moves : List (K × Transfer T)) (k : K) :
    (group moves).lookup k =
      if k ∈ moves.map Prod.fst then
        some (moves.filterMap fun (key, m) => if k = key then some m else none)
      else none := by
  split
  · rename_i mem
    exact lookup_of_mem (group_keys moves)
      (List.mem_map.mpr ⟨k, List.mem_eraseDups.mpr mem, rfl⟩)
  · rename_i missing
    apply List.lookup_eq_none_iff.mpr
    intro pair h
    obtain ⟨key, hk, rfl⟩ := List.mem_map.mp h
    have ne : k ≠ key := fun e => missing (e.symm ▸ List.mem_eraseDups.mp hk)
    simpa using ne

theorem group_lookup_getD (moves : List (K × Transfer T)) (k : K) :
    ((group moves).lookup k).getD [] =
      moves.filterMap fun (key, m) => if k = key then some m else none := by
  rw [group_lookup]
  split
  · rfl
  · rename_i missing
    symm
    apply List.filterMap_eq_nil_iff.mpr
    intro pair hp
    have ne : k ≠ pair.1 := fun eq => missing (eq.symm ▸ List.mem_map_of_mem hp)
    simp [ne]

end Publication

/-- One simultaneous list per position across all bundles. The right-hand
    side specifies each receipt independently using its source in the final
    partition. No split history or cached source appears in the result. -/
theorem Assignment.publish_splits (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) (frame : FrameLayout T) :
    (s.publish frame wf packed part done).splits =
      Publication.group ((List.finRange bs.size).flatMap fun i =>
        (s.slices i).filterMap fun x =>
          Publication.receive frame (Publication.sourceFor (s.slices i) x) x) := by
  unfold publish
  dsimp only
  apply congrArg Publication.group
  apply congrArg List.flatten
  apply List.map_congr_left
  intro i _
  exact Publication.splitMoves_eq (part i) (packed.valid _ (Array.getElem_mem i.isLt)) frame

/-- Each supplied binding on the selected arm contributes exactly its
    nonidentity move. Repeated arguments remain separate list entries. -/
theorem Assignment.publish_edge (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) (frame : FrameLayout T) (e : BlockEdgeId) :
    let pub := s.publish frame wf packed part done
    (pub.edges.lookup e).getD [] =
      (scan.connections.filterMap (Publication.edgeMove pub.occurrences)).filterMap
        (fun (key, m) => if e = key then some m else none) := by
  exact Publication.group_lookup_getD _ e

end CloverJIT.Allocation
