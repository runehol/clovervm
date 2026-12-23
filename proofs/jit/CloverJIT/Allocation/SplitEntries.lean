import CloverJIT.Allocation.PublishedSequences
import CloverJIT.Allocation.RunSuppliers

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {p : Position} {ty : T.AllocationType}

namespace Publication

/-- An occupied slice has at most one run at p. Keep its storage even
    when the slice contributes no move to the parallel transfer. -/
def splitEntry (frame : FrameLayout T) (p : Position) (os : List (Occurrence T ty))
    (ss : List (Slice T ty)) (pair : Slice T ty × Option Position) :
    Option (T.ProgramStorage × Option (Transfer T)) :=
  let x := pair.1
  if (x.coverage os pair.2).any (fun i => decide (i.contains p)) then
    x.location.map fun l => ((l.project frame).storage,
      (receive frame (sourceFor ss x) x).bind fun (q, m) => if p = q then some m else none)
  else none

end Publication

open Publication

/-- A proof view of split publication in bundle and slice order. -/
def Assignment.splitEntries (s : Assignment bs) (frame : FrameLayout T) (p : Position) :=
  (List.finRange bs.size).flatMap fun i =>
    (Slice.withOutgoing (s.slices i)).filterMap
      (splitEntry frame p bs[i].occurrences (s.slices i))

def Occupant.occupiedAt (frame : FrameLayout T) (p : Position) (x : Occupant T) :=
  if x.coverage.any (fun i => decide (i.contains p)) then some (x.location.project frame).storage
  else none

theorem Assignment.splitEntries_storage (s : Assignment bs) (frame : FrameLayout T)
    (p : Position) :
    (s.splitEntries frame p).map Prod.fst = s.occupants.filterMap (Occupant.occupiedAt frame p) := by
  rw [splitEntries, List.map_flatMap, occupants, List.filterMap_flatMap]
  apply congrArg List.flatten
  apply List.map_congr_left
  intro i _
  rw [List.map_filterMap, List.filterMap_filterMap]
  apply congrArg (fun f => (Slice.withOutgoing (s.slices i)).filterMap f)
  funext ⟨x, out⟩
  simp only [splitEntry]
  cases x.location <;> simp only [Option.map_none, Option.map_some, Option.bind_none,
    Option.bind_some, Occupant.occupiedAt] <;> split <;> rfl

theorem Assignment.splitEntries_nodup (free : s.ConflictFree a)
    (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame) (p : Position) :
    ((s.splitEntries frame p).map Prod.fst).Nodup := by
  rw [splitEntries_storage]
  have projected := free.project target laws
  rw [List.pairwise_map] at projected
  apply List.Pairwise.filterMap _ _ projected
  intro x y clear u hu v hv eq
  unfold Occupant.occupiedAt at hu hv
  split at hu <;> try contradiction
  rename_i left
  split at hv <;> try contradiction
  rename_i right
  obtain ⟨i, hi, li⟩ := List.any_eq_true.mp left
  obtain ⟨j, hj, lj⟩ := List.any_eq_true.mp right
  simp only [decide_eq_true_eq, Interval.contains] at li lj
  have overlap : i.overlaps j := Nat.lt_of_le_of_lt (Nat.max_le.mpr ⟨li.1, lj.1⟩)
    (Nat.lt_min.mpr ⟨li.2, lj.2⟩)
  have storage := (Option.some.inj hu).trans (eq.trans (Option.some.inj hv).symm)
  have alias : Location.interferes a (x.project frame).location
      (y.project frame).location = true := by
    simp only [Occupant.project, Location.interferes, decide_eq_true_eq, storage]
    exact target.refl _
  apply Bool.false_ne_true
  rw [← clear, Occupant.conflicts, Bool.and_eq_true]
  exact ⟨alias, List.any_eq_true.mpr ⟨i, hi, List.any_eq_true.mpr
    ⟨j, hj, decide_eq_true overlap⟩⟩⟩

private theorem receive_info {x : Slice T ty} {src : Option (Slice T ty)}
    {m : Transfer T} (hit : receive frame src x = some (p, m)) :
    x.incoming = some p ∧ ∃ l, x.location = some l ∧ (l.project frame).storage = m.dst.storage := by
  cases inc : x.incoming <;> simp [receive, inc] at hit
  cases src <;> simp at hit
  rename_i y
  cases loc : y.location <;> simp [loc] at hit
  cases dst : x.location <;> simp [dst] at hit
  unfold move at hit
  split at hit
  · contradiction
  · cases hit
    exact ⟨rfl, _, rfl, rfl⟩

private theorem entry_move {b : Bundle T} {ss : List (Slice T b.allocationType)}
    (part : ValidPartition b ss) {x : Slice T b.allocationType} {out : Option Position}
    (hx : (x, out) ∈ Slice.withOutgoing ss) (frame : FrameLayout T) (p : Position) :
    (splitEntry frame p b.occurrences ss (x, out)).bind Prod.snd =
      (receive frame (sourceFor ss x) x).bind fun (q, m) => if p = q then some m else none := by
  unfold splitEntry
  dsimp only
  cases hit : receive frame (sourceFor ss x) x with
  | none => split <;> cases x.location <;> rfl
  | some pair =>
    obtain ⟨q, m⟩ := pair
    obtain ⟨inc, l, loc, _⟩ := receive_info hit
    by_cases same : p = q
    · subst q
      obtain ⟨i, hi, here⟩ := part.origin_covered hx (origin := .incoming p) (by simp [inc])
      have yes : ((x.coverage b.occurrences out).any fun j => decide (j.contains p)) = true :=
        List.any_eq_true.mpr ⟨i, hi, decide_eq_true here⟩
      rw [ite_eq_left yes, loc]
      rfl
    · split <;> simp [same, loc]

private theorem select_eq {A B : Type} {xs : List A} {f g : A → Option B}
    (eq : ∀ x ∈ xs, f x = g x) : xs.filterMap f = xs.filterMap g := by
  induction xs with
  | nil => rfl
  | cons x xs ih =>
    obtain ⟨head, tail⟩ := List.forall_mem_cons.mp eq
    rw [List.filterMap_cons, List.filterMap_cons, head, ih tail]

theorem Assignment.splitEntries_moves (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) (frame : FrameLayout T) (p : Position) :
    (s.splitEntries frame p).filterMap Prod.snd =
      ((s.publish frame wf packed part done).splits.lookup p).getD [] := by
  rw [publish_splits, group_lookup_getD, splitEntries, List.filterMap_flatMap, List.filterMap_flatMap]
  apply congrArg List.flatten
  apply List.map_congr_left
  intro i _
  rw [List.filterMap_filterMap, List.filterMap_filterMap]
  conv =>
    rhs
    arg 2
    rw [← SliceEntry.fst_entries (s.slices i)]
  rw [List.filterMap_map]
  apply select_eq
  rintro ⟨x, out⟩ hx
  exact entry_move (part i) hx frame p

/-- Every retained transfer writes its own row's storage. -/
theorem Assignment.splitEntries_destination {d : T.ProgramStorage} {m : Transfer T}
    (mem : (d, some m) ∈ s.splitEntries frame p) : m.dst.storage = d := by
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp mem
  obtain ⟨⟨x, out⟩, _, eq⟩ := List.mem_filterMap.mp row
  simp only [splitEntry] at eq
  split at eq <;> try contradiction
  obtain ⟨l, loc, pair⟩ := Option.map_eq_some_iff.mp eq
  obtain ⟨rfl, hit⟩ := Prod.mk.inj pair
  obtain ⟨⟨q, t⟩, recvd, chosen⟩ := Option.bind_eq_some_iff.mp hit
  obtain ⟨_, l', loc', dest⟩ := receive_info recvd
  have same := Option.some.inj (loc.symm.trans loc')
  subst l'
  by_cases h : p = q
  · simp [h] at chosen
    subst t
    exact dest.symm
  · simp [h] at chosen

private theorem absent_destination {K M : Type} {rows : List (K × Option M)}
    {dst : M → K} (unique : (rows.map Prod.fst).Nodup)
    (aligned : ∀ {d m}, (d, some m) ∈ rows → dst m = d)
    {k : K} (absent : (k, none) ∈ rows) {m : M} (written : m ∈ rows.filterMap Prod.snd) :
    dst m ≠ k := by
  obtain ⟨⟨d, val⟩, mem, eq⟩ := List.mem_filterMap.mp written
  change val = some m at eq
  subst val
  rw [aligned mem]
  have ne := List.pairwise_map.mp unique
  have rel : rows.Pairwise (fun x y => x.1 = y.1 → x.2 = y.2) :=
    ne.imp fun h e => False.elim (h e)
  have both := List.Pairwise.forall_of_forall_of_flip (fun _ _ _ => rfl) rel
    (rel.imp fun h e => (h e.symm).symm) mem absent
  intro same
  cases both same

theorem Assignment.split_no_write (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) (free : s.ConflictFree a)
    (target : TargetLaws a scratch) (laws : FrameLayoutLaws a s frame)
    {d : T.ProgramStorage} (absent : (d, none) ∈ s.splitEntries frame p)
    {m : Transfer T} (written : m ∈ ((s.publish frame wf packed part done).splits.lookup p).getD []) :
    m.dst.storage ≠ d := by
  rw [← splitEntries_moves wf packed part done] at written
  exact absent_destination (dst := fun t => t.dst.storage) (splitEntries_nodup free target laws p)
    (fun h => splitEntries_destination h) absent written

/-- A continuing run cannot be in a slice receiving at p. If the slice
    received there, its first run would start after this run had started. -/
private theorem no_receipt {b : Bundle T} {ss : List (Slice T b.allocationType)}
    (part : ValidPartition b ss) (wf : WellFormedBundle a b)
    {x : Slice T b.allocationType} {out : Option Position}
    (hx : (x, out) ∈ Slice.withOutgoing ss) {r : Run}
    (hr : r ∈ x.runs b.occurrences out) (cont : r.origin.start < p) :
    x.incoming ≠ some p := by
  intro inc
  obtain ⟨first, head, org⟩ := part.first_incoming hx inc
  have ordered := part.internalNonOverlap wf hx
  have pos := part.run_nonempty hx first (List.mem_of_mem_head? head)
  rw [org, Origin.start] at pos
  rw [Slice.coverage, List.pairwise_map] at ordered
  cases rows : x.runs b.occurrences out with
  | nil => simp [rows] at head
  | cons y rest =>
    rw [rows] at head hr ordered
    cases head
    rcases List.mem_cons.mp hr with rfl | tail
    · rw [org, Origin.start] at cont
      exact Nat.lt_irrefl _ cont
    · exact Nat.not_lt.mpr (Nat.le_trans (Nat.le_of_lt pos)
        ((List.pairwise_cons.mp ordered).1 _ tail)) cont

/-- Both a continuing run and an omitted identity receipt contribute
    (storage, none). A real receipt contributes its exact published move. -/
theorem Assignment.splitEntries_run {i : Fin bs.size} {x : Slice T bs[i].allocationType}
    {out : Option Position} {l : Location T bs[i].allocationType} {r : Run}
    (part : s.Partitioned) (wf : WellFormedBundle a bs[i])
    (hx : (x, out) ∈ Slice.withOutgoing (s.slices i)) (loc : x.location = some l)
    (hr : r ∈ x.runs bs[i].occurrences out) (after : r.availableAfter p) :
    ((l.project frame).storage, if r.origin = .incoming p then
      (receive frame (sourceFor (s.slices i) x) x).map Prod.snd else none) ∈
        s.splitEntries frame p := by
  refine List.mem_flatMap.mpr ⟨i, List.mem_finRange _, List.mem_filterMap.mpr ⟨(x, out), hx, ?_⟩⟩
  have yes : ((x.coverage bs[i].occurrences out).any fun j => decide (j.contains p)) = true :=
    List.any_eq_true.mpr ⟨r.interval, List.mem_map_of_mem hr, decide_eq_true ⟨after.1, after.2.1⟩⟩
  simp only [splitEntry, yes, ite_true, loc, Option.map_some]
  cases hit : receive frame (sourceFor (s.slices i) x) x with
  | none => simp
  | some pair =>
    obtain ⟨q, m⟩ := pair
    have inc := (receive_info hit).1
    rcases after.2.2 with cont | org
    · have ne : p ≠ q := fun eq => no_receipt (part i) wf hx hr cont (eq.symm ▸ inc)
      have diff : r.origin ≠ .incoming p := by
        intro eq
        rw [eq, Origin.start] at cont
        exact Nat.lt_irrefl _ cont
      simp [ne, diff]
    · have same := (part i).incoming_origin hx hr org
      cases Option.some.inj (same.symm.trans inc)
      simp [org]

end CloverJIT.Allocation
