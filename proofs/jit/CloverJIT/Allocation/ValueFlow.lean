import CloverJIT.Allocation.ValidityProofs

namespace CloverJIT.Allocation

variable {T : Target} {a : AllocationTarget T} {b : Bundle T}
  {ty : T.AllocationType} {p : Position}

/-- The anchor identifies the value. Its definition position witnesses timing. -/
def supplyingDefinition (os : List (Occurrence T ty)) (k : Nat) :
    Option (OccurrenceAnchor × Position) :=
  (os.take k).foldl (fun prior o =>
    match o.kind with
    | .defn => some (o.anchor, o.position)
    | .use => prior) none

theorem supplyingDefinition.uses {os : List (Occurrence T ty)} {i j : Nat}
    (le : i ≤ j) (uses : ∀ o ∈ (os.drop i).take (j-i), o.kind = .use) :
    supplyingDefinition os j = supplyingDefinition os i := by
  unfold supplyingDefinition
  rw [← Nat.add_sub_of_le le, take_sum, List.foldl_append]
  generalize (os.drop i).take (j-i) = xs at *
  induction xs with
  | nil => rfl
  | cons x xs ih =>
    rw [List.foldl_cons, (List.forall_mem_cons.mp uses).1]
    exact ih (List.forall_mem_cons.mp uses).2

theorem supplyingDefinition.atUse (wf : WellFormedBundle a b) {k : Nat}
    {u : Occurrence T b.allocationType} (atK : b.occurrences[k]? = some u)
    (use : u.kind = .use) :
    ∃ d ∈ b.occurrences.take k, d.kind = .defn ∧
      supplyingDefinition b.occurrences k = some (d.anchor, d.position) := by
  obtain ⟨d, os, eq, hd⟩ := wf.leadingDefinition
  cases k with
  | zero => simp [eq] at atK; simp [← atK, hd] at use
  | succ k =>
    simp only [supplyingDefinition, eq, List.take_succ_cons, List.foldl_cons, hd]
    clear atK use eq
    generalize os.take k = xs
    induction xs generalizing d with
    | nil => exact ⟨d, by simp, hd, rfl⟩
    | cons x xs ih =>
      rw [List.foldl_cons]
      cases hx : x.kind with
      | defn =>
        obtain ⟨y, hy, h, e⟩ := ih x hx
        exact ⟨y, .tail _ hy, h, e⟩
      | use =>
        obtain ⟨y, hy, h, e⟩ := ih d hd
        refine ⟨y, ?_, h, e⟩
        exact List.mem_cons.mpr ((List.mem_cons.mp hy).imp_right (List.mem_cons_of_mem _))

namespace ValidPartition

variable {ss xs : List (Slice T b.allocationType)} {s : Slice T b.allocationType}
  {k : Nat}

/-- Facts retained while walking the final partition from left to right. -/
private structure Tail (b : Bundle T) (ss xs : List (Slice T b.allocationType))
    (k : Nat) : Prop where
  indices : k :: xs.map Slice.endIdx = xs.map Slice.beginIdx ++ [b.occurrences.length]
  members : Slice.withOutgoing xs ⊆ Slice.withOutgoing ss
  sorted : (xs.flatMap (Slice.positions b.occurrences)).Pairwise (· ≤ ·)
  prior : ∀ o ∈ b.occurrences.take k, ∀ q ∈ xs.flatMap (Slice.positions b.occurrences),
    o.orderPosition ≤ q

private theorem Tail.step (h : ValidPartition b ss) (t : Tail b ss (s :: xs) k) :
    k = s.beginIdx ∧ s.beginIdx ≤ s.endIdx ∧ Tail b ss xs s.endIdx := by
  have idx := t.indices
  simp only [List.map_cons, List.cons_append, List.cons.injEq] at idx
  have mem := t.members (by rw [Slice.withOutgoing]; exact List.mem_cons_self)
  have le := (member_bounds h mem).1
  have sorted := t.sorted
  rw [List.flatMap_cons, List.pairwise_append] at sorted
  refine ⟨idx.1, le, idx.2, ?_, sorted.2.1, ?_⟩
  · intro e he
    apply t.members
    rw [Slice.withOutgoing]
    exact .tail _ he
  · intro o ho q hq
    have eq : b.occurrences.take s.endIdx =
        b.occurrences.take k ++ s.selected b.occurrences := by
      rw [idx.1, Slice.selected, ← take_sum, Nat.add_sub_of_le le]
    rw [eq] at ho
    rcases List.mem_append.mp ho with l | r
    · exact t.prior o l q (List.mem_append_right _ hq)
    · exact sorted.2.2 _ (List.mem_append_right _ (List.mem_map_of_mem r)) q hq

private theorem Tail.receives (h : ValidPartition b ss) (t : Tail b ss xs k)
    (inc : xs.head?.bind Slice.incoming = some p) :
    ∃ u, b.occurrences[k]? = some u ∧ u.kind = .use ∧ p ≤ early u.position := by
  induction xs generalizing k p with
  | nil => contradiction
  | cons x xs ih =>
    change x.incoming = some p at inc
    obtain ⟨rfl, le, rest⟩ := t.step h
    have ends := h.2.2.2.2.1 _ (t.members (by rw [Slice.withOutgoing]; exact List.mem_cons_self))
    simp only [Slice.endpoints, inc, Option.isSome_some] at ends
    have sorted := t.sorted
    simp only [List.flatMap_cons, Slice.positions, inc, Option.toList_some,
      List.cons_append, List.pairwise_cons] at sorted
    split at ends
    · rename_i eq
      simp only [Bool.true_and] at ends
      obtain ⟨q, out⟩ := Option.isSome_iff_exists.mp ends
      unfold Slice.outgoing at out
      split at out
      · contradiction
      obtain ⟨u, atK, use, bound⟩ := ih rest out
      refine ⟨u, eq ▸ atK, use, Nat.le_trans (sorted.1 q ?_) bound⟩
      apply List.mem_append_right
      cases xs with
      | nil => contradiction
      | cons y ys =>
        change y.incoming = some q at out
        simp [Slice.positions, out]
    · rename_i ne
      cases e : b.occurrences[x.beginIdx]? with
      | none => simp [e] at ends
      | some u =>
        simp [e] at ends
        refine ⟨u, rfl, ends, ?_⟩
        have head : (x.selected b.occurrences).head? = some u := by
          simp [Slice.selected, List.head?_take, List.head?_drop, e,
            show x.endIdx - x.beginIdx ≠ 0 by omega]
        have bound := sorted.1 _ (List.mem_append_left _
          (List.mem_map_of_mem (f := Occurrence.orderPosition) (List.mem_of_mem_head? head)))
        simpa [Occurrence.orderPosition, ends] using bound

/-- A destination may be empty. The first eventual use still bounds the
    point, and every later definition must follow that use strictly. -/
private theorem Tail.later (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (t : Tail b ss xs k) (inc : xs.head?.bind Slice.incoming = some p) :
    ∀ d ∈ b.occurrences.drop k, d.kind = .defn → p < d.orderPosition := by
  obtain ⟨u, atK, use, bound⟩ := t.receives h inc
  have sep := wf.separated.drop (i := k)
  have head : (b.occurrences.drop k).head? = some u := by simpa using atK
  cases e : b.occurrences.drop k with
  | nil => simp [e] at head
  | cons x xs =>
    simp [e] at head
    subst x
    rw [e, List.pairwise_cons] at sep
    intro d hd defn
    rcases List.mem_cons.mp hd with rfl | hd
    · simp [use] at defn
    have le := sep.1 d hd defn
    rw [Occurrence.orderPosition, defn]
    exact Nat.lt_trans (Nat.lt_of_le_of_lt (Nat.le_trans bound (early_le _))
      u.minimumCoverage_contains.2) (Nat.lt_of_le_of_lt le (lt_next _))

private def Active (xs : List (Slice T ty)) (p : Position) :=
  ∃ x ∈ xs, x.incoming = some p

private theorem Active.mem (act : Active xs p) :
    p ∈ xs.flatMap (Slice.positions b.occurrences) := by
  obtain ⟨x, hx, e⟩ := act
  exact List.mem_flatMap.mpr ⟨x, hx, by simp [Slice.positions, e]⟩

/-- Between two receipts at P, the intervening slice can only consume
    uses. Its immediate successor must receive at P too. -/
private theorem Tail.repeatPoint (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (t : Tail b ss (s :: xs) k) (inc : s.incoming = some p) (act : Active xs p) :
    xs.head?.bind Slice.incoming = some p ∧
    supplyingDefinition b.occurrences s.endIdx = supplyingDefinition b.occurrences k := by
  obtain ⟨rfl, le, rest⟩ := t.step h
  have later := t.later h wf (p := p) inc
  have sorted := t.sorted
  rw [List.flatMap_cons, List.pairwise_append] at sorted
  have lower := sorted.2.2 p (by simp [Slice.positions, inc])
  have pm := Active.mem (b := b) act
  constructor
  · cases xs with
    | nil => simp at pm
    | cons y ys =>
      have head : ∀ q, (y.positions b.occurrences).head? = some q → q = p := by
        intro q he
        have ord := rest.sorted
        rw [List.flatMap_cons] at pm ord lower
        cases e : y.positions b.occurrences with
        | nil => simp [e] at he
        | cons r rs =>
          simp [e] at he
          subst r
          rw [e, List.cons_append] at pm ord lower
          refine Nat.le_antisymm ?_ (lower q List.mem_cons_self)
          rcases List.mem_cons.mp pm with rfl | mem
          · exact Nat.le_refl _
          exact (List.pairwise_cons.mp ord).1 p mem
      cases iy : y.incoming with
      | some q =>
        exact iy.trans (congrArg some (head q (by simp [Slice.positions, iy])))
      | none =>
        have first := h.firstGroup
          (rest.members (by rw [Slice.withOutgoing]; exact List.mem_cons_self))
        cases sel : y.selected b.occurrences with
        | nil => simp [sel, iy] at first
        | cons d ds =>
          simp [sel, iy] at first
          have dm : d ∈ y.selected b.occurrences := by simp [sel]
          have lt := later d (List.mem_of_mem_drop (i := s.endIdx - s.beginIdx) (by
            have e := (rest.step h).1
            rw [List.drop_drop, Nat.add_sub_of_le le, e]
            exact List.mem_of_mem_take dm)) first
          have dp := head d.orderPosition (by simp [Slice.positions, iy, sel])
          exact False.elim (Nat.ne_of_lt lt dp.symm)
  · apply supplyingDefinition.uses le
    intro d hd
    cases defn : d.kind with
    | use => rfl
    | defn =>
      have lt := later d (List.mem_of_mem_take hd) defn
      have dp := sorted.2.2 _ (List.mem_append_right _
        (List.mem_map_of_mem (f := Occurrence.orderPosition) hd)) p pm
      exact False.elim (Nat.not_lt_of_ge dp lt)

end ValidPartition

/-- A singleton list certifies uniqueness even if two entries were identical. -/
def Slice.sources (xs : List (Slice T ty)) (p : Position) :=
  (Slice.withOutgoing xs).filterMap fun (s, out) => if out = some p then some s else none

theorem Slice.mem_sources_iff {xs : List (Slice T ty)} {x : Slice T ty} :
    x ∈ Slice.sources xs p ↔ (x, some p) ∈ Slice.withOutgoing xs := by
  constructor
  · intro mem
    obtain ⟨⟨y, out⟩, hy, eq⟩ := List.mem_filterMap.mp mem
    by_cases same : out = some p
    · simp [same] at eq
      subst y out
      exact hy
    · simp [same] at eq
  · exact fun mem => List.mem_filterMap.mpr ⟨(x, some p), mem, by simp⟩

namespace ValidPartition

variable {ss xs : List (Slice T b.allocationType)} {k : Nat}

private theorem no_source {ys : List (Slice T ty)} (inactive : ¬ Active ys p) :
    Slice.sources ys p = [] := by
  induction ys with
  | nil => rfl
  | cons x xs ih =>
    have rest : ¬ Active xs p := fun ⟨y, hy, eq⟩ => inactive ⟨y, .tail _ hy, eq⟩
    have ne : x.outgoing (xs.head?.bind Slice.incoming) ≠ some p := by
      unfold Slice.outgoing
      split
      · simp
      · cases xs with
        | nil => simp
        | cons y ys => exact fun eq => rest ⟨y, by simp, eq⟩
    simpa [Slice.sources, Slice.withOutgoing, ne] using ih rest

private def Agrees (b : Bundle T) (xs : List (Slice T b.allocationType)) (p : Position)
    (k : Nat) :=
  ∀ y ∈ xs, y.incoming = some p →
    supplyingDefinition b.occurrences y.beginIdx = supplyingDefinition b.occurrences k

/-- A suffix starting in the destination run has already passed its source.
    In every other active suffix the source is still present exactly once. -/
private theorem Tail.source (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    (t : Tail b ss xs k) (act : Active xs p) :
    if xs.head?.bind Slice.incoming = some p then
      Slice.sources xs p = [] ∧ Agrees b xs p k
    else ∃ src, Slice.sources xs p = [src] ∧ Agrees b xs p src.endIdx ∧
      ∃ u, b.occurrences[src.endIdx]? = some u ∧ u.kind = .use ∧ p ≤ early u.position ∧
        ∀ d ∈ b.occurrences.take src.endIdx, d.orderPosition ≤ p := by
  induction xs generalizing k with
  | nil => simp [Active] at act
  | cons x xs ih =>
    obtain ⟨rfl, _, rest⟩ := t.step h
    have eq : Slice.sources (x :: xs) p =
        if x.outgoing (xs.head?.bind Slice.incoming) = some p
        then x :: Slice.sources xs p else Slice.sources xs p := by
      simp only [Slice.sources, Slice.withOutgoing, List.filterMap_cons]
      by_cases out : x.outgoing (xs.head?.bind Slice.incoming) = some p <;> simp [out]
    change (if x.incoming = some p then _ else _)
    split
    · rename_i inc
      have ne : x.outgoing (xs.head?.bind Slice.incoming) ≠ some p := by
        simp [Slice.outgoing, inc]
        exact fun n e => n e.symm
      rw [eq, ite_eq_right ne]
      have : Decidable (Active xs p) := by unfold Active; infer_instance
      by_cases active : Active xs p
      · obtain ⟨head, same⟩ := t.repeatPoint h wf inc active
        have tailResult := ih rest active
        rw [ite_eq_left head] at tailResult
        refine ⟨tailResult.1, ?_⟩
        intro y hy ey
        rcases List.mem_cons.mp hy with rfl | hy
        · rfl
        exact (tailResult.2 y hy ey).trans same
      · refine ⟨no_source active, ?_⟩
        intro y hy ey
        rcases List.mem_cons.mp hy with rfl | hy
        · rfl
        exact False.elim (active ⟨y, hy, ey⟩)
    · rename_i ne
      have active : Active xs p := by
        obtain ⟨y, hy, ey⟩ := act
        exact ⟨y, (List.mem_cons.mp hy).resolve_left (by rintro rfl; contradiction), ey⟩
      have tailResult := ih rest active
      have lift : ∀ j, Agrees b xs p j → Agrees b (x :: xs) p j := by
        intro j agree y hy ey
        exact agree y ((List.mem_cons.mp hy).resolve_left (by rintro rfl; contradiction)) ey
      rw [eq]
      split at tailResult
      · rename_i head
        obtain ⟨u, hu, use, bound⟩ := rest.receives h head
        refine ⟨x, by simp [Slice.outgoing, head, ne, tailResult.1], lift _ tailResult.2,
          u, hu, use, bound, fun d hd => rest.prior d hd p (Active.mem active)⟩
      · rename_i head
        obtain ⟨src, e, agree, facts⟩ := tailResult
        refine ⟨src, ?_, lift _ agree, facts⟩
        unfold Slice.outgoing
        split <;> simp [e]

/-- All destinations at a split point read the same definition from the
    unique outgoing slice. The source's exclusive end is the next use. -/
theorem splitSource (h : ValidPartition b ss) (wf : WellFormedBundle a b)
    {dst : Slice T b.allocationType} (mem : dst ∈ ss) (inc : dst.incoming = some p) :
    ∃ src d u, Slice.sources ss p = [src] ∧
      d ∈ b.occurrences.take src.endIdx ∧ d.kind = .defn ∧
      b.occurrences[src.endIdx]? = some u ∧ u.kind = .use ∧
      next d.position ≤ p ∧ p ≤ early u.position ∧
      supplyingDefinition b.occurrences src.endIdx = some (d.anchor, d.position) ∧
      ∀ y ∈ ss, y.incoming = some p →
        supplyingDefinition b.occurrences y.beginIdx = some (d.anchor, d.position) := by
  have t : Tail b ss ss 0 := ⟨h.2.1, fun _ m => m, h.2.2.2.2.2, by simp⟩
  have result := t.source h wf (p := p) ⟨dst, mem, inc⟩
  rw [ite_eq_right (by simp [h.2.2.1])] at result
  obtain ⟨src, unique, agree, u, atK, use, upper, lower⟩ := result
  obtain ⟨d, hd, defn, origin⟩ := supplyingDefinition.atUse wf atK use
  refine ⟨src, d, u, unique, hd, defn, atK, use, ?_, upper, origin,
    fun y hy ey => (agree y hy ey).trans origin⟩
  simpa [Occurrence.orderPosition, defn] using lower d hd

end ValidPartition
end CloverJIT.Allocation
