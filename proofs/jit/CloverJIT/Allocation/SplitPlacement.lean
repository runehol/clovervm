import CloverJIT.Allocation.BlockPlacement
import CloverJIT.Allocation.EntryOrigins

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {s : Assignment bs} {scan : LiveRangeScan T} {frame : FrameLayout T}
  {scratch : Scratch T} {blocks : List BlockShape} {p : Position}

/-- Scanner obligation in graph numbering order. A range's coverage is
    computed from its definition and last use, including lone definitions. -/
def LiveRangeScan.RangesContained (scan : LiveRangeScan T) (blocks : List BlockShape) : Prop :=
  ∀ r ∈ scan.liveRanges, ∀ interval, r.coverage = some interval →
    ∃ i b, blocks[i]? = some b ∧
      let start := ((blocks.take i).map BlockShape.width).sum
      start ≤ interval.start ∧ interval.stop ≤ b.stop start

/-- The numerical boundary corresponding to a schedule position. Both
    arms of a conditional branch start with the common exit phase. -/
def BlockShape.boundary (b : BlockShape) (start : Position) : CloverJIT.Position → Position
  | .body i => start + 2 * (i + 1)
  | .beforeTerminator => start + 2 * (b.body.length + 1)
  | .edge _ => b.exitPosition start

private theorem start_even (blocks : List BlockShape) :
    (blocks.map BlockShape.width).sum % 2 = 0 := by
  induction blocks with
  | nil => rfl
  | cons b rest ih => simp [BlockShape.width, Nat.add_mod, ih]

/-- At an instruction the split is the entire schedule. At a branch exit
    it precedes the selected arm's transfers, as given by placeBlock_at. -/
theorem Publication.split_attachment (pub : Publication T) (h : pub.UniqueDestinations)
    {start : Position} {b : BlockShape} (base : start % 2 = 0)
    (even : p % 2 = 0) (lo : start < p) (hi : p < b.stop start) :
    ∃ pos rest, b.boundary start pos = p ∧
      (schedule (pub.placeBlock h start b)).atPosition pos =
      some (pub.splitSequence h p ++ rest) := by
  by_cases interior : p < b.exitPosition start
  · let i := (p - start) / 2 - 1
    have bounds : i ≤ b.body.length ∧ p = start + 2 * (i + 1) := by
      unfold BlockShape.exitPosition at interior
      unfold i
      simp only [Position] at *
      constructor <;> omega
    rw [bounds.2]
    rcases Nat.lt_or_eq_of_le bounds.1 with lt | eq
    · exact ⟨.body i, [], rfl, by simp [placeBlock_at, List.getElem?_eq_getElem lt]⟩
    · exact ⟨.beforeTerminator, [], by simp [BlockShape.boundary, eq],
        by simp [placeBlock_at, eq]⟩
  · have atExit : p = b.exitPosition start := by
      apply Nat.le_antisymm _ (Nat.le_of_not_lt interior)
      unfold BlockShape.stop at hi
      split at hi
      · exact Nat.le_of_lt hi
      · exact Nat.le_of_lt_succ hi
    subst p
    have arm : ∃ arm edge, b.terminator.atArm arm = some edge := by
      unfold BlockShape.stop at hi
      cases term : b.terminator with
      | terminal => rw [term] at hi; exact (Nat.lt_irrefl _ hi).elim
      | unconditionalBranch _ e => exact ⟨.unconditional, e, rfl⟩
      | conditionalBranch _ t _ => exact ⟨.trueEdge, t, rfl⟩
    obtain ⟨arm, edge, hit⟩ := arm
    exact ⟨.edge arm, pub.edgeSequence h edge.moves, rfl, by simp [placeBlock_at, hit]⟩

/-- Even empty bridges and repeated receipts are bounded by the original
    scanned definition and a use in that same range. -/
theorem Assignment.split_in_block (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (contained : scan.RangesContained blocks)
    {i : Fin bs.size} {x : Slice T bs[i].allocationType}
    (hx : x ∈ s.slices i) (inc : x.incoming = some p) :
    p % 2 = 0 ∧ ∃ j b, blocks[j]? = some b ∧
      let start := ((blocks.take j).map BlockShape.width).sum
      start < p ∧ p < b.stop start := by
  have hb := Array.getElem_mem i.isLt
  obtain ⟨src, d, u, _, _, _, atK, use, lo, hi, supplier, _⟩ :=
    (part i).splitSource (packed.valid _ hb) hx inc
  obtain ⟨r, hr, o, ho, cov, first, head, sup⟩ := PackingCorrect.packed_use wf packed hb atK use
  have pos := (Prod.mk.inj (Option.some.inj (supplier.symm.trans sup))).2
  obtain ⟨interval, hit, _, covers⟩ := (wf.1 r hr).coverage
  obtain ⟨j, b, found, left, right⟩ := contained r hr interval hit
  refine ⟨((part i).2.2.2.1 x hx).2 p (by simp [inc]), j, b, found, ?_, ?_⟩
  · rw [pos] at lo
    have start := Nat.le_trans left (covers first (List.mem_of_mem_head? head)).1
    exact Nat.lt_of_le_of_lt (Nat.le_trans start first.minimumCoverage_contains.1)
      (Nat.lt_of_lt_of_le (lt_next _) lo)
  · have stop := Nat.le_trans (covers o ho).2 right
    rw [cov] at stop
    exact Nat.lt_of_lt_of_le (Nat.lt_of_le_of_lt (Nat.le_trans hi (early_le _))
      u.minimumCoverage_contains.2) stop

/-- Every published split phase appears intact at a position in the placed
    graph. An edge schedule may append transfers after the split phase. -/
theorem Assignment.published_split_placed (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    (contained : scan.RangesContained blocks) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    ∀ p moves, (p, moves) ∈ pub.splits →
      ∃ j : Nat, ∃ b placed pos seq rest, blocks[j]? = some b ∧
        b.boundary ((blocks.take j).map BlockShape.width).sum pos = p ∧
        (pub.placeBlocks h blocks)[j]? = some placed ∧
        (schedule placed).atPosition pos = some seq ∧
        seq.map ParallelTransfer.assignments = moves :: rest := by
  intro pub h p moves row
  have receipt : pub.splits.lookup p = some moves ∧
      ∃ i, ∃ x ∈ s.slices i, x.incoming = some p := by
    unfold pub at row ⊢
    rw [publish_splits] at row ⊢
    obtain ⟨q, hq, eq⟩ := List.mem_map.mp row
    cases eq
    constructor
    · rw [Publication.group_lookup, ite_eq_left (List.mem_eraseDups.mp hq)]
    obtain ⟨⟨_, m⟩, hm, rfl⟩ := List.mem_map.mp (List.mem_eraseDups.mp hq)
    obtain ⟨i, _, hi⟩ := List.mem_flatMap.mp hm
    obtain ⟨x, hx, receipt⟩ := List.mem_filterMap.mp hi
    refine ⟨i, x, hx, ?_⟩
    simp [Publication.receive, Option.bind_eq_some_iff] at receipt
    obtain ⟨_, inc, _, _, _, _, _, _, move⟩ := receipt
    unfold Publication.move at move
    split at move
    · contradiction
    · cases move
      exact inc
  obtain ⟨hit, i, x, hx, inc⟩ := receipt
  obtain ⟨even, j, b, found, lo, hi⟩ := split_in_block wf packed valid.1 contained hx inc
  obtain ⟨pos, suffix, atP, attached⟩ :=
    pub.split_attachment h (start_even (blocks.take j)) even lo hi
  refine ⟨j, b, _, pos, _, suffix.map ParallelTransfer.assignments, found, atP, ?_, attached, ?_⟩
  · rw [Publication.placeBlocks_at, found, Nat.zero_add]
    rfl
  · simp [Publication.splitSequence_exact, hit]

end CloverJIT.Allocation
