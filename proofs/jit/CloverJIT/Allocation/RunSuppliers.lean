import CloverJIT.Allocation.ValueFlow
import CloverJIT.Allocation.Publication

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {a : AllocationTarget T} {b : Bundle T}
  {ss : List (Slice T b.allocationType)} {s : Slice T b.allocationType}
  {out : Option Position} {p : Position}

/-- An incoming run continues the value just before the slice's first index,
    even when the slice owns no occurrences. -/
def Run.supplier (os : List (Occurrence T ty)) (s : Slice T ty) (r : Run) :
    Option (OccurrenceAnchor × Position) :=
  match r.origin with
  | .definition k q => some (k, q)
  | .incoming _ => supplyingDefinition os s.beginIdx

theorem ValidPartition.incoming_origin (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) {r : Run}
    (hr : r ∈ s.runs b.occurrences out) (inc : r.origin = .incoming p) :
    s.incoming = some p := by
  have m := List.mem_map_of_mem (f := Run.origin) hr
  rw [inc, h.origins mem] at m
  rcases List.mem_append.mp m with first | later
  · simpa using first
  · obtain ⟨o, _, eq⟩ := List.mem_filterMap.mp later
    cases hk : o.kind <;> simp [Occurrence.definitionOrigin, hk] at eq

theorem ValidPartition.run_supplier (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (mem : (s, out) ∈ Slice.withOutgoing ss) {r : Run}
    (hr : r ∈ s.runs b.occurrences out) :
    ∃ k q, r.supplier b.occurrences s = some (k, q) := by
  unfold Run.supplier
  cases org : r.origin with
  | definition k q => exact ⟨k, q, rfl⟩
  | incoming p =>
    have inc := h.incoming_origin mem hr org
    have hs := (h.member_endpoints mem).1
    obtain ⟨_, d, _, _, _, _, _, _, _, _, _, recv⟩ := h.splitSource wf hs inc
    exact ⟨_, _, recv s hs inc⟩

-- Scanning the selected occurrences updates the last supplier exactly
-- when a definition starts a new run. The outgoing point only extends it.
private theorem scan_last (os : List (Occurrence T ty)) (x : Slice T ty)
    (r : Run) (xs : List (Occurrence T ty)) (p : Position) :
    ∃ last, (Run.scan (some p) r xs).getLast? = some last ∧ p ≤ last.stop ∧
      last.supplier os x = xs.foldl (fun prior o => match o.kind with
        | .defn => some (o.anchor, o.position)
        | .use => prior) (r.supplier os x) := by
  induction xs generalizing r with
  | nil => exact ⟨r.extend p, rfl, Nat.le_max_right _ _, rfl⟩
  | cons o xs ih =>
    cases hk : o.kind with
    | use =>
      simp only [Run.scan, hk, List.foldl_cons]
      exact ih (r.extend o.minimumCoverage.stop)
    | defn =>
      obtain ⟨last, eq, le, supply⟩ := ih (Run.defined o)
      refine ⟨last, ?_, le, ?_⟩
      · simp [Run.scan, hk, List.getLast?_cons, eq]
      · simp only [List.foldl_cons, hk]
        exact supply

theorem ValidPartition.last_supplier (h : ValidPartition b ss)
    (mem : (s, some p) ∈ Slice.withOutgoing ss) :
    ∃ last, (s.runs b.occurrences (some p)).getLast? = some last ∧ p ≤ last.stop ∧
      last.supplier b.occurrences s = supplyingDefinition b.occurrences s.endIdx := by
  have first := h.firstGroup mem
  have le := (h.member_bounds mem).1
  have cut : b.occurrences.take s.endIdx =
      b.occurrences.take s.beginIdx ++ s.selected b.occurrences := by
    rw [Slice.selected, ← take_sum, Nat.add_sub_of_le le]
  unfold supplyingDefinition
  rw [cut, List.foldl_append]
  unfold Slice.runs
  cases inc : s.incoming with
  | some q => exact scan_last _ _ ⟨.incoming q, q⟩ _ p
  | none =>
    cases xs : s.selected b.occurrences with
    | nil => simp [xs, inc] at first
    | cons d rest =>
      simp [xs, inc] at first
      simp only [List.foldl_cons, first]
      exact scan_last _ _ (Run.defined d) rest p

theorem ValidPartition.first_incoming (h : ValidPartition b ss)
    (mem : (s, out) ∈ Slice.withOutgoing ss) (inc : s.incoming = some p) :
    ∃ first, (s.runs b.occurrences out).head? = some first ∧ first.origin = .incoming p := by
  have eq := congrArg List.head? (h.origins mem)
  simp only [List.head?_map, inc, Option.toList_some, List.map_cons,
    List.cons_append, List.head?_cons] at eq
  exact Option.map_eq_some_iff.mp eq

/-- The transfer still reads a source whose coverage ends exactly at p. -/
def Run.availableBefore (p : Position) (r : Run) : Prop :=
  r.origin.start < p ∧ p ≤ r.stop

/-- An instruction definition starting at p reserves storage but has yet
    to produce its value. An incoming transfer has already supplied it. -/
def Run.availableAfter (p : Position) (r : Run) : Prop :=
  r.origin.start ≤ p ∧ p < r.stop ∧ (r.origin.start < p ∨ r.origin = .incoming p)

/-- One source reaches the boundary from the left. Its final run and every
    run receiving there agree on both the definition anchor and its position. -/
theorem ValidPartition.split_suppliers (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (hs : s ∈ ss) (inc : s.incoming = some p) :
    ∃ src last k q, Slice.sources ss p = [src] ∧ (src, some p) ∈ Slice.withOutgoing ss ∧
      (src.runs b.occurrences (some p)).getLast? = some last ∧
      last.availableBefore p ∧
      last.supplier b.occurrences src = some (k, q) ∧
      ∀ y o, (y, o) ∈ Slice.withOutgoing ss → y.incoming = some p →
        ∃ first, (y.runs b.occurrences o).head? = some first ∧ first.origin = .incoming p ∧
          first.availableAfter p ∧ first.supplier b.occurrences y = some (k, q) := by
  obtain ⟨src, d, _, unique, _, _, _, _, lower, _, supply, recv⟩ := h.splitSource wf hs inc
  have mem : (src, some p) ∈ Slice.withOutgoing ss := by
    rw [← Slice.mem_sources_iff, unique]
    exact List.mem_singleton_self _
  obtain ⟨last, hl, le, eq⟩ := h.last_supplier mem
  have lastDef := eq.trans supply
  refine ⟨src, last, d.anchor, d.position, unique, mem, hl, ⟨?_, le⟩, lastDef, ?_⟩
  · cases org : last.origin with
    | definition k q =>
      simp [Run.supplier, org] at lastDef
      exact lastDef.2.symm ▸ Nat.lt_of_lt_of_le (lt_next d.position) lower
    | incoming q =>
      have iq := h.incoming_origin mem (List.mem_of_getLast? hl) org
      exact (h.member_endpoints mem).2 q p iq rfl
  · intro y o hy iy
    obtain ⟨first, hf, org⟩ := h.first_incoming hy iy
    have pos := h.run_nonempty hy first (List.mem_of_mem_head? hf)
    rw [org, Origin.start] at pos
    refine ⟨first, hf, org, ⟨by rw [org]; exact Nat.le_refl _, pos, Or.inr org⟩, ?_⟩
    rw [Run.supplier, org]
    exact recv y (h.member_endpoints hy).1 iy

variable {bs : Array (Bundle T)} {V : Type}

/-- Types depend only on the bundle, including for runs with no occurrences. -/
def bundleType (bs : Array (Bundle T)) (i : Fin bs.size) (_ : OccurrenceAnchor) :
    Option T.AllocationType := some bs[i].allocationType

/-- Values depend on the supplying definition in this execution. Types depend
    on the bundle. A split preserves both indices. -/
def Assignment.Agrees (s : Assignment bs) (frame : FrameLayout T)
    (expected : Fin bs.size → OccurrenceAnchor → V) (physical : AnyStorage T → V)
    (available : Run → Prop) : Prop :=
  ∀ (i : Fin bs.size) (x : Slice T bs[i].allocationType) out,
    (x, out) ∈ Slice.withOutgoing (s.slices i) →
    ∀ loc, x.location = some loc →
    ∀ r ∈ x.runs bs[i].occurrences out, available r →
    ∀ k q, r.supplier bs[i].occurrences x = some (k, q) →
      physical (.program (loc.project frame).storage) = expected i k

end CloverJIT.Allocation
