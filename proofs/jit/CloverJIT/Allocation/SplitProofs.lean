import CloverJIT.Allocation.Split
import CloverJIT.Allocation.ValidityProofs

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {os : List (Occurrence T ty)}
  {x : Slice T ty} {c : Cut} {pre post : List (Slice T ty)} {out : Option Position}

private theorem any_witness {α : Type} {v : Option α} {f : α → Bool}
    (h : v.any f = true) : ∃ a, v = some a ∧ f a = true := by
  cases v with
  | none => contradiction
  | some a => exact ⟨a, rfl, h⟩

namespace Slice.LegalCut

theorem unassigned (h : x.LegalCut os out c) : x.location = none :=
  Option.isNone_iff_eq_none.mp h.1

-- The library proof of List.take_add uses Classical.choice.
private theorem take_sum {α : Type} (xs : List α) (i j : Nat) :
    xs.take (i + j) = xs.take i ++ (xs.drop i).take j := by
  induction i generalizing xs with
  | zero => simp
  | succ i ih => cases xs <;> simp [Nat.succ_add, ih]

theorem selected (h : x.LegalCut os out c) :
    x.selected os = (x.left c).selected os ++ (x.right c).selected os := by
  obtain ⟨_, lo, hi, _⟩ := h
  simp only [Slice.selected, left, right]
  rw [show x.endIdx - x.beginIdx = (c.index - x.beginIdx) + (x.endIdx - c.index) by omega,
    take_sum, List.drop_drop, show x.beginIdx + (c.index - x.beginIdx) = c.index by omega]

private theorem children (h : x.LegalCut os (x.outgoing out) c)
    (parent : x.endpoints os (x.outgoing out) = true) :
    (x.left c).endpoints os ((x.left c).outgoing (x.right c).incoming) = true ∧
    (x.right c).endpoints os ((x.right c).outgoing out) = true := by
  obtain ⟨_, lo, hi, rule⟩ := h
  constructor
  · by_cases eq : c.index = x.beginIdx
    · cases tr : c.transfer with
      | none => simp [tr, eq] at rule
      | some p =>
        simp only [tr, eq, ite_true] at rule
        obtain ⟨q, inc, lt⟩ := any_witness rule.2.1
        have ne : q ≠ p := Nat.ne_of_lt (of_decide_eq_true lt)
        simp [endpoints, left, right, outgoing, eq, inc, tr, ne]
    · have ne : x.beginIdx ≠ x.endIdx := by omega
      simp only [endpoints, ne, ite_false] at parent
      simpa only [endpoints, left, Ne.symm eq, ite_false] using parent
  · by_cases eq : c.index = x.endIdx
    · cases tr : c.transfer with
      | none => simp [tr, eq] at rule
      | some p =>
        simp only [tr, eq, ite_true] at rule
        obtain ⟨q, ho, lt⟩ := any_witness rule.2.2
        have ne : p ≠ q := Nat.ne_of_lt (of_decide_eq_true lt)
        unfold outgoing at ho
        split at ho
        · contradiction
        · simp [endpoints, right, outgoing, eq, ho, tr, ne]
    · cases tr : c.transfer with
      | none =>
        simp only [tr] at rule
        obtain ⟨d, hd, kind⟩ := Option.map_eq_some_iff.mp rule.2.2
        simp [endpoints, right, eq, hd, kind, tr]
      | some p =>
        simp only [tr, eq, ite_false] at rule
        obtain ⟨u, hu, ok⟩ := any_witness rule.2.2
        simp [endpoints, right, eq, hu, (Bool.and_eq_true _ _).mp ok |>.1, tr]

end Slice.LegalCut

private theorem insert_ordered {l r : List Position} {p : Position}
    (sorted : (l ++ r).Pairwise (· ≤ ·))
    (lo : ∃ v, l.getLast? = some v ∧ v ≤ p)
    (hi : ∃ v, r.head? = some v ∧ p ≤ v) :
    (l ++ p :: r).Pairwise (· ≤ ·) := by
  obtain ⟨a, ha, le⟩ := lo
  obtain ⟨b, hb, ge⟩ := hi
  obtain ⟨ls, rs, cross⟩ := List.pairwise_append.mp sorted
  refine List.pairwise_append.mpr ⟨ls, List.pairwise_cons.mpr ⟨?_, rs⟩, ?_⟩
  · obtain ⟨tail, rfl⟩ := List.head?_eq_some_iff.mp hb
    intro y hy
    rcases List.mem_cons.mp hy with rfl | h
    · exact ge
    · exact Nat.le_trans ge ((List.pairwise_cons.mp rs).1 _ h)
  · intro x hx y hy
    rcases List.mem_cons.mp hy with rfl | h
    · obtain ⟨front, rfl⟩ := List.getLast?_eq_some_iff.mp ha
      rcases List.mem_append.mp hx with h | h
      · exact Nat.le_trans ((List.pairwise_append.mp ls).2.2 _ h a (by simp)) le
      · rwa [List.mem_singleton.mp h]
    · exact cross _ hx _ h

private theorem lower_neighbor (h : x.LegalCut os out c) {p : Position}
    (tr : c.transfer = some p) :
    ∃ v, ((x.left c).positions os).getLast? = some v ∧ v ≤ p := by
  obtain ⟨_, lo, _, rule⟩ := h
  simp only [tr] at rule
  by_cases eq : c.index = x.beginIdx
  · simp only [eq, ite_true] at rule
    obtain ⟨q, inc, lt⟩ := any_witness rule.2.1
    exact ⟨q, by simp [Slice.positions, Slice.left, Slice.selected, eq, inc],
      Nat.le_of_lt (of_decide_eq_true lt)⟩
  · have bound := rule.2.1
    simp only [eq, ite_false] at bound
    obtain ⟨o, ho, le⟩ := any_witness bound
    refine ⟨o.orderPosition, ?_, of_decide_eq_true le⟩
    simp [Slice.positions, Slice.left, Slice.selected, List.getLast?_append,
      List.getLast?_take, List.getElem?_drop,
      show c.index - x.beginIdx ≠ 0 by omega,
      show x.beginIdx + (c.index - x.beginIdx - 1) = c.index - 1 by omega, ho]

private theorem upper_neighbor
    (h : x.LegalCut os (x.outgoing (post.head?.bind Slice.incoming)) c) {p : Position}
    (tr : c.transfer = some p) :
    ∃ v, (((x.right c).selected os).map Occurrence.orderPosition ++
      post.flatMap (Slice.positions os)).head? = some v ∧ p ≤ v := by
  obtain ⟨_, _, hi, rule⟩ := h
  simp only [tr] at rule
  have bound := rule.2.2
  by_cases eq : c.index = x.endIdx
  · simp only [eq, ite_true] at bound
    obtain ⟨q, ho, lt⟩ := any_witness bound
    unfold Slice.outgoing at ho
    split at ho
    · contradiction
    cases post with
    | nil => contradiction
    | cons y ys =>
      change y.incoming = some q at ho
      exact ⟨q, by simp [Slice.right, Slice.selected, eq, Slice.positions, ho],
        Nat.le_of_lt (of_decide_eq_true lt)⟩
  · simp only [eq, ite_false] at bound
    obtain ⟨o, ho, ok⟩ := any_witness bound
    refine ⟨o.orderPosition, ?_, of_decide_eq_true ((Bool.and_eq_true _ _).mp ok).2⟩
    simp [Slice.right, Slice.selected, List.head?_append, List.head?_take, List.head?_drop,
      show x.endIdx - c.index ≠ 0 by omega, ho]

private theorem split_order
    (h : x.LegalCut os (x.outgoing (post.head?.bind Slice.incoming)) c)
    (sorted : ((pre ++ x :: post).flatMap (Slice.positions os)).Pairwise (· ≤ ·)) :
    ((pre ++ x.left c :: x.right c :: post).flatMap (Slice.positions os)).Pairwise (· ≤ ·) := by
  let l := pre.flatMap (Slice.positions os) ++ (x.left c).positions os
  let r := ((x.right c).selected os).map Occurrence.orderPosition ++
    post.flatMap (Slice.positions os)
  have old : (l ++ r).Pairwise (· ≤ ·) := by
    simp only [List.flatMap_append, List.flatMap_cons, Slice.positions, h.selected,
      List.map_append, List.append_assoc] at sorted
    simpa only [l, r, Slice.positions, show (x.left c).incoming = x.incoming from rfl,
      List.append_assoc] using sorted
  suffices (l ++ c.transfer.toList ++ r).Pairwise (· ≤ ·) by
    simpa only [l, r, List.flatMap_append, List.flatMap_cons, Slice.positions,
      show (x.right c).incoming = c.transfer from rfl, List.append_assoc] using this
  cases tr : c.transfer with
  | none => simpa using old
  | some p =>
    simp only [Option.toList_some, List.append_assoc, List.singleton_append]
    obtain ⟨v, hv, le⟩ := lower_neighbor h tr
    exact insert_ordered old ⟨v, by simp [l, List.getLast?_append, hv], le⟩ (upper_neighbor h tr)

/-- The outgoing point of the predecessor is unchanged, including when
    it supplies several destinations. Both proofs below use the same prefix. -/
private theorem same_front (pre : List (Slice T ty)) (x : Slice T ty)
    (post : List (Slice T ty)) (c : Cut) :
    ∃ front,
      Slice.withOutgoing (pre ++ x :: post) = front ++ Slice.withOutgoing (x :: post) ∧
      Slice.withOutgoing (pre ++ x.left c :: x.right c :: post) =
        front ++ Slice.withOutgoing (x.left c :: x.right c :: post) := by
  induction pre with
  | nil => exact ⟨[], rfl, rfl⟩
  | cons z zs ih =>
    obtain ⟨front, before, after⟩ := ih
    refine ⟨(z, z.outgoing ((zs ++ x :: post).head?.bind Slice.incoming)) :: front, ?_, ?_⟩
    · simp only [List.cons_append, Slice.withOutgoing, before]
    · simp only [List.cons_append, Slice.withOutgoing, after]
      cases zs <;> rfl

private theorem split_indices (n : Nat)
    (h : 0 :: (pre ++ x :: post).map Slice.endIdx =
      (pre ++ x :: post).map Slice.beginIdx ++ [n]) (c : Cut) :
    0 :: (pre ++ x.left c :: x.right c :: post).map Slice.endIdx =
      (pre ++ x.left c :: x.right c :: post).map Slice.beginIdx ++ [n] := by
  have eq : (0 :: pre.map Slice.endIdx) ++ (x.endIdx :: post.map Slice.endIdx) =
      (pre.map Slice.beginIdx ++ [x.beginIdx]) ++ (post.map Slice.beginIdx ++ [n]) := by
    simpa [List.append_assoc] using h
  obtain ⟨a, b⟩ := List.append_inj eq (by simp [Nat.add_comm])
  have ins : (0 :: pre.map Slice.endIdx) ++ c.index :: (x.endIdx :: post.map Slice.endIdx) =
      (pre.map Slice.beginIdx ++ [x.beginIdx]) ++ c.index :: (post.map Slice.beginIdx ++ [n]) := by
    rw [a, b]
  simpa [Slice.left, Slice.right, List.append_assoc] using ins

theorem ValidPartition.split {b : Bundle T}
    {pre post : List (Slice T b.allocationType)} {x : Slice T b.allocationType}
    (valid : ValidPartition b (pre ++ x :: post))
    (h : x.LegalCut b.occurrences (x.outgoing (post.head?.bind Slice.incoming)) c) :
    ValidPartition b (pre ++ x.left c :: x.right c :: post) := by
  obtain ⟨_, indices, first, bounds, ends, sorted⟩ := valid
  refine ⟨by simp, split_indices _ indices c, ?_, ?_, ?_, split_order h sorted⟩
  · cases pre <;> exact first
  · simp only [List.forall_mem_append, List.forall_mem_cons] at bounds ⊢
    refine ⟨bounds.1, ⟨h.2.1, bounds.2.1.2⟩, ⟨h.2.2.1, ?_⟩, bounds.2.2⟩
    have rule := h.2.2.2
    intro p hp
    have eq : c.transfer = some p := by simpa [Slice.right] using hp
    rw [eq] at rule
    exact rule.1
  · obtain ⟨front, old, new⟩ := same_front pre x post c
    rw [old] at ends
    rw [new]
    simp only [List.forall_mem_append, Slice.withOutgoing, List.forall_mem_cons,
      List.head?_cons, Option.bind_some] at ends ⊢
    obtain ⟨l, r⟩ := h.children ends.2.1
    exact ⟨ends.1, l, r, ends.2.2⟩

namespace Assignment

variable {bs : Array (Bundle T)} {s t : Assignment bs} {i : Fin bs.size} {n : Nat}

private theorem split_parts (step : s.split i n c = some t) :
    ∃ pre x post, s.slices i = pre ++ x :: post ∧
      x.LegalCut bs[i].occurrences (x.outgoing (post.head?.bind Slice.incoming)) c ∧
      t = s.replace i (pre ++ x.left c :: x.right c :: post) := by
  unfold split at step
  cases eq : (s.slices i).drop n with
  | nil => simp [eq] at step
  | cons x post =>
    simp only [eq] at step
    split at step
    · rename_i legal
      exact ⟨_, x, post, by rw [← eq, List.take_append_drop], legal,
        (Option.some.inj step).symm⟩
    · contradiction

/-- No current occupant changes its location, coverage or list order. -/
theorem split_occupants (step : s.split i n c = some t) :
    t.occupants = s.occupants := by
  obtain ⟨pre, x, post, eq, legal, rfl⟩ := split_parts step
  unfold occupants
  simp only [List.flatMap_def]
  apply congrArg List.flatten
  apply List.map_congr_left
  intro j _
  by_cases same : i = j
  · subst j
    obtain ⟨front, before, after⟩ := same_front pre x post c
    simp only [replace, dite_true, eq, after, before, List.filterMap_append]
    simp [Slice.withOutgoing, legal.unassigned, Slice.left, Slice.right]
  · simp [replace, same]

theorem split_preserves_valid {a : AllocationTarget T}
    (valid : s.Valid a) (step : s.split i n c = some t) : t.Valid a := by
  have same := split_occupants step
  refine ⟨?_, ?_, by unfold ConflictFree; rw [same]; exact valid.2.2⟩
  · obtain ⟨pre, x, post, eq, legal, rfl⟩ := split_parts step
    intro j
    by_cases e : i = j
    · subst j
      have v := valid.1 i
      rw [eq] at v
      simpa [replace] using v.split legal
    · simpa [replace, e] using valid.1 j
  · obtain ⟨pre, x, post, eq, _, rfl⟩ := split_parts step
    intro j
    by_cases e : i = j
    · subst j
      have v := valid.2.1 i
      rw [eq] at v
      simp only [replace, dite_true, List.forall_mem_append, List.forall_mem_cons] at v ⊢
      refine ⟨v.1, ?_, ?_, v.2.2⟩ <;> simp [Slice.left, Slice.right]
    · simpa [replace, e] using valid.2.1 j

end Assignment
end CloverJIT.Allocation
