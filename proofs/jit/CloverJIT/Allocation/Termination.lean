import CloverJIT.Allocation.StrategyProofs

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T} {w : Weight T}
  {s t : Assignment bs} {i : Fin bs.size} {n : Nat}

def Bundle.sliceLimit (b : Bundle T) : Nat :=
  b.occurrences.length + (b.occurrences.map (·.position)).foldr max 0 / 2 + 1

private theorem le_greatest {p : Nat} {ps : List Nat} (mem : p ∈ ps) :
    p ≤ ps.foldr max 0 := by
  induction ps with
  | nil => contradiction
  | cons q qs ih =>
    rw [List.foldr_cons]
    rcases List.mem_cons.mp mem with rfl | h
    · exact Nat.le_max_left _ _
    · exact Nat.le_trans (ih h) (Nat.le_max_right _ _)

/-- Traverse a nonempty suffix. Each slice consumes an occurrence or
    advances the lower bound on the next incoming point by at least two. -/
private theorem suffix_bound {b : Bundle T} {xs : List (Slice T b.allocationType)}
    {lo p : Nat} (ne : xs ≠ [])
    (indices : lo :: xs.map Slice.endIdx = xs.map Slice.beginIdx ++ [b.occurrences.length])
    (bounds : ∀ x ∈ xs, x.beginIdx ≤ x.endIdx ∧ ∀ q ∈ x.incoming.toList, q % 2 = 0)
    (ends : ∀ e ∈ Slice.withOutgoing xs, Slice.endpoints b.occurrences e.1 e.2 = true)
    (sorted : (xs.flatMap (Slice.positions b.occurrences)).Pairwise (· ≤ ·))
    (lower : ∀ q ∈ xs.flatMap (Slice.positions b.occurrences), p ≤ q) :
    xs.length + lo + p / 2 ≤ b.sliceLimit := by
  induction xs generalizing lo p with
  | nil => contradiction
  | cons x xs ih =>
    simp only [List.map_cons, List.cons_append, List.cons.injEq] at indices
    obtain ⟨rfl, indices⟩ := indices
    rw [Slice.withOutgoing, List.forall_mem_cons] at ends
    obtain ⟨hx, ends⟩ := ends
    rw [List.flatMap_cons, List.forall_mem_append] at lower
    rw [List.flatMap_cons, List.pairwise_append] at sorted
    have ⟨le, even⟩ := bounds x (by simp)
    have rest := (List.forall_mem_cons.mp bounds).2
    simp only [Slice.endpoints] at hx
    rw [List.length_cons]
    by_cases empty : x.beginIdx = x.endIdx
    · simp only [empty, ite_true, Bool.and_eq_true] at hx
      obtain ⟨r, hr⟩ := Option.isSome_iff_exists.mp hx.1
      obtain ⟨q, hq⟩ := Option.isSome_iff_exists.mp hx.2
      unfold Slice.outgoing at hq
      split at hq
      · contradiction
      rename_i diff
      have mem : r ∈ x.positions b.occurrences := by simp [Slice.positions, hr]
      have hpr := lower.1 r mem
      have er := even r (by simp [hr])
      cases xs with
      | nil => contradiction
      | cons y ys =>
        change y.incoming = some q at hq
        have eq := (rest y (by simp)).2 q (by simp [hq])
        have mq : q ∈ y.positions b.occurrences := by simp [Slice.positions, hq]
        have lt := Nat.lt_of_le_of_ne (sorted.2.2 r mem q
          (List.mem_append_left _ mq)) (fun e => diff (hr.trans ((congrArg some e).trans hq.symm)))
        have tail := ih (p := q) (by simp) indices rest ends sorted.2.1 (by
          have h := sorted.2.1
          simp only [List.flatMap_cons, Slice.positions, hq, Option.toList_some,
            List.cons_append, List.nil_append, List.pairwise_cons] at h ⊢
          exact List.forall_mem_cons.mpr ⟨Nat.le_refl _, h.1⟩)
        simp only [Position] at er
        simp only [Position] at eq
        omega
    · cases xs with
      | cons y ys =>
        have tail := ih (by simp) indices rest ends sorted.2.1 lower.2
        omega
      | nil =>
        simp only [List.map_nil, List.nil_append, List.cons.injEq] at indices
        have lt : x.beginIdx < b.occurrences.length := by omega
        let o := b.occurrences[x.beginIdx]
        have mem : o ∈ x.selected b.occurrences := by
          apply List.mem_of_getElem? (i := 0)
          simp [Slice.selected, List.getElem?_drop, o,
            show 0 < x.endIdx - x.beginIdx by omega, lt]
        have hp := lower.1 o.orderPosition (List.mem_append_right _ (List.mem_map_of_mem mem))
        have hm := le_greatest
          (List.mem_map_of_mem (f := fun u => u.position) (List.getElem_mem lt))
        have ho : o.orderPosition ≤ o.position + 2 := by
          cases k : o.kind <;> simp [Occurrence.orderPosition, k, next, early] <;> omega
        unfold Bundle.sliceLimit
        simp only [List.length_nil, o, Position] at *
        omega

theorem ValidPartition.slice_bound {b : Bundle T} {xs : List (Slice T b.allocationType)}
    (h : ValidPartition b xs) : xs.length ≤ b.sliceLimit := by
  obtain ⟨ne, idx, _, bounds, ends, sorted⟩ := h
  simpa using suffix_bound (b := b) (p := 0) (by simpa using ne) idx bounds ends sorted
    (fun _ _ => Nat.zero_le _)

namespace Assignment

def remainingSplitBudget (s : Assignment bs) : Nat :=
  ((List.finRange bs.size).map fun j => bs[j].sliceLimit - (s.slices j).length).sum

private theorem add_once {α : Type} [DecidableEq α] (f : α → Nat) (i : α)
    (js : List α) (nd : js.Nodup) :
    (js.map (fun j => f j + if j = i then 1 else 0)).sum =
      (js.map f).sum + (if i ∈ js then 1 else 0) := by
  induction js with
  | nil => simp
  | cons j js ih =>
    obtain ⟨ne, rest⟩ := List.nodup_cons.mp nd
    by_cases same : j = i
    · subst j
      simp only [List.map_cons, List.sum_cons, ih rest, List.mem_cons, ne, or_false,
        ite_true, ite_false]
      exact Nat.add_right_comm _ _ _
    · simp only [List.map_cons, List.sum_cons, ih rest, List.mem_cons, same, Ne.symm same,
        false_or, ite_false, Nat.add_assoc, Nat.zero_add]

theorem split_budget {c : Cut} (valid : s.Valid a)
    (step : s.split i n c = some t) :
    s.remainingSplitBudget = t.remainingSplitBudget + 1 := by
  have bound := ((split_preserves_valid valid step).1 i).slice_bound
  obtain ⟨pre, x, post, eq, _, rfl⟩ := split_parts step
  simp only [replace, dite_true, List.length_append, List.length_cons] at bound
  let u := s.replace i (pre ++ x.left c :: x.right c :: post)
  have row (j : Fin bs.size) :
      bs[j].sliceLimit - (s.slices j).length =
        bs[j].sliceLimit - (u.slices j).length + (if j = i then 1 else 0) := by
    by_cases same : i = j
    · subst j
      simp only [eq, u, replace, dite_true, ite_true, List.length_append, List.length_cons]
      omega
    · simp only [u, replace, same, Ne.symm same, dite_false, ite_false, Nat.add_zero]
  unfold remainingSplitBudget
  let f := fun j : Fin bs.size => bs[j].sliceLimit - (u.slices j).length
  simp only [row]
  rw [add_once f i _ (List.nodup_finRange _)]
  simp only [List.mem_finRange, ite_true, f, u]

theorem place_budget {loc : Location T bs[i].allocationType}
    (step : s.place a w i n loc = some t) :
    t.remainingSplitBudget = s.remainingSplitBudget := by
  unfold remainingSplitBudget
  apply congrArg List.sum
  apply List.map_congr_left
  intro j _
  have h := congrArg List.length (place_priorities step j)
  have len (r : Assignment bs) : (r.entries j).length = (r.slices j).length := by
    simpa only [List.length_map, entries] using congrArg List.length (SliceEntry.fst_entries (r.slices j))
  simp only [List.length_map, len] at h
  rw [h]

end Assignment

namespace Pending

abbrev Bit := Priority × Bool

def higher (x y : Priority) : Bool := decide (¬ x.lower y)

def value : List Bit → Nat
  | [] => 0
  | (_, bit) :: xs => (if bit then 2 ^ xs.length else 0) + value xs

def bits (xs : List Bit) := value (xs.mergeSort fun x y => higher x.1 y.1)

private theorem value_lt (xs : List Bit) : value xs < 2 ^ xs.length := by
  induction xs with
  | nil => decide
  | cons x xs ih =>
    rw [value, List.length_cons, Nat.pow_succ]
    split <;> omega

/-- Keep each pair of corresponding bits together while sorting by their
    shared priority. This also keeps equal priorities in the same order. -/
structure Change where
  priority : Priority
  old : Bool
  new : Bool
  deriving DecidableEq

def Change.beforeBit (d : Change) : Bit := (d.priority, d.old)
def Change.afterBit (d : Change) : Bit := (d.priority, d.new)

def Change.allowed (p : Priority) (d : Change) :=
  d.new = d.old ∨ d.priority.lower p ∨ d = ⟨p, true, false⟩

private def cmp (x y : Change) := higher x.priority y.priority

private theorem sorted_decrease {p : Priority} {ds : List Change}
    (sorted : ds.Pairwise (fun x y => cmp x y = true))
    (ok : ∀ d ∈ ds, Change.allowed p d) (hit : Change.mk p true false ∈ ds) :
    value (ds.map Change.afterBit) < value (ds.map Change.beforeBit) := by
  induction ds with
  | nil => contradiction
  | cons d ds ih =>
    by_cases same : d = ⟨p, true, false⟩
    · subst d
      have lt := value_lt (ds.map Change.afterBit)
      simp only [List.length_map] at lt
      simp only [List.map_cons, Change.afterBit, Change.beforeBit, value, List.length_map,
        Bool.false_eq_true, ite_false, ite_true]
      omega
    · have mem := (List.mem_cons.mp hit).resolve_left (Ne.symm same)
      obtain ⟨front, rest⟩ := List.pairwise_cons.mp sorted
      have high := front _ mem
      simp only [cmp, higher, decide_eq_true_eq] at high
      have eq := (ok d (by simp)).resolve_right (fun h => h.elim high same)
      have lt := ih rest (List.forall_mem_cons.mp ok).2 mem
      simp only [List.map_cons, value, List.length_map, Change.afterBit, Change.beforeBit, eq]
      omega

theorem decrease {p : Priority} {ds : List Change}
    (ok : ∀ d ∈ ds, Change.allowed p d) (hit : Change.mk p true false ∈ ds) :
    bits (ds.map Change.afterBit) < bits (ds.map Change.beforeBit) := by
  have sorted := List.pairwise_mergeSort (le := cmp)
    (by
      intro x y z xy yz
      simp only [cmp, higher, decide_eq_true_eq, Priority.lower, not_or] at *
      have a := Nat.le_of_not_lt xy.1
      have b := Nat.le_of_not_lt yz.1
      refine ⟨Nat.not_lt_of_le (Nat.le_trans b a), fun ⟨h, lt⟩ => ?_⟩
      have eq : x.priority.rank = y.priority.rank :=
        Nat.le_antisymm (h.symm ▸ b : x.priority.rank ≤ y.priority.rank) a
      exact Nat.not_lt_of_le (Nat.le_trans
        (Nat.le_of_not_lt (fun v => yz.2 ⟨eq.symm.trans h, v⟩))
        (Nat.le_of_not_lt (fun v => xy.2 ⟨eq, v⟩))) lt)
    (by
      intro x y
      simp only [cmp, higher, Bool.or_eq_true, decide_eq_true_eq]
      by_cases h : x.priority.lower y.priority
      · right
        intro rev
        rcases h with h | h <;> rcases rev with r | r <;> omega
      · exact .inl h) ds
  have perm := (List.mergeSort_perm ds cmp)
  unfold bits
  rw [← List.map_mergeSort (r := cmp) (by intros; rfl),
      ← List.map_mergeSort (r := cmp) (by intros; rfl)]
  exact sorted_decrease sorted (fun d h => ok d (perm.mem_iff.mp h)) (perm.mem_iff.mpr hit)

end Pending

namespace Assignment

open Pending SliceEntry

private def bit (w : Weight T) (j : Fin bs.size) (e : SliceEntry T bs[j].allocationType) : Bit :=
  (e.1.priority w bs[j].occurrences e.2, e.1.location.isNone)

private def rowBits (s : Assignment bs) (w : Weight T) (j : Fin bs.size) :=
  (s.entries j).map (bit (bs := bs) w j)

def pendingBits (s : Assignment bs) (w : Weight T) :=
  bits ((List.finRange bs.size).flatMap (s.rowBits w))

/-- Proof measure only. The strategy never sorts or evaluates these bits. -/
def measure (s : Assignment bs) (w : Weight T) : Nat × Nat :=
  (s.remainingSplitBudget, s.pendingBits w)

/-- A row of the assignment before and after installation. -/
private def Changes (p : Priority) (selected : Prop) (xs ys : List Bit) : Prop :=
  ∃ ds : List Change, xs = ds.map Change.beforeBit ∧ ys = ds.map Change.afterBit ∧
    (∀ d ∈ ds, Change.allowed p d) ∧ (selected → Change.mk p true false ∈ ds)

private theorem Changes.append {p : Priority} {u v : Prop} {xs ys xs' ys' : List Bit}
    (l : Changes p u xs ys) (r : Changes p v xs' ys') :
    Changes p (u ∨ v) (xs ++ xs') (ys ++ ys') := by
  obtain ⟨ds, rfl, rfl, ok, hit⟩ := l
  obtain ⟨es, rfl, rfl, ok', hit'⟩ := r
  exact ⟨ds ++ es, (List.map_append).symm, (List.map_append).symm,
    List.forall_mem_append.mpr ⟨ok, ok'⟩, fun h => List.mem_append.mpr (h.imp hit hit')⟩

private theorem Changes.weaken {p : Priority} {u v : Prop} {xs ys : List Bit}
    (h : Changes p u xs ys) (f : v → u) : Changes p v xs ys := by
  obtain ⟨ds, l, r, ok, hit⟩ := h
  exact ⟨ds, l, r, ok, hit ∘ f⟩

private theorem evictions {inc : Occupant T} {p : Priority} (ok : s.permits a w inc p)
    (j : Fin bs.size) (xs : List (SliceEntry T bs[j].allocationType))
    (mem : ∀ e ∈ xs, e ∈ s.entries j) :
    Changes p False (xs.map (bit (bs := bs) w j))
      ((xs.map (evict a inc bs[j].occurrences)).map (bit (bs := bs) w j)) := by
  let f := bit (bs := bs) w j
  let clear := evict a inc bs[j].occurrences
  let change := fun e => Change.mk (f e).1 (f e).2 (f (clear e)).2
  refine ⟨xs.map change, ?_, ?_, ?_, False.elim⟩
  · rw [List.map_map]; rfl
  · rw [List.map_map, List.map_map]
    apply List.map_congr_left
    intro e _
    simp only [Function.comp_apply, change, clear, evict]
    split <;> rfl
  · intro d hd
    obtain ⟨e, he, rfl⟩ := List.mem_map.mp hd
    by_cases hit : e.victim a inc bs[j].occurrences
    · exact .inr (.inl (permits_victim ok (mem e he) hit).2)
    · exact .inl (by simp only [change, clear, evict]; split; contradiction; rfl)

theorem place_pendingBits {loc : Location T bs[i].allocationType}
    (step : s.place a w i n loc = some t) : t.pendingBits w < s.pendingBits w := by
  obtain ⟨pre, e, post, _, eq, unassigned, _, ok, rfl⟩ := place_parts step
  let u := s.install a i pre post e loc
  let p := e.1.priority w bs[i].occurrences e.2
  have row (j : Fin bs.size) : Changes p (i = j) (s.rowBits w j) (u.rowBits w j) := by
    unfold rowBits u
    by_cases same : i = j
    · subst j
      rw [install_selected a loc eq, eq]
      have l := evictions ok i pre (by intro z hz; rw [eq]; simp [hz])
      have r := evictions ok i post (by intro z hz; rw [eq]; simp [hz])
      have mid : Changes p True [bit (bs := bs) w i e]
          [bit (bs := bs) w i (e.setLocation (some loc))] := by
        refine ⟨[⟨p, true, false⟩], ?_, rfl, ?_, fun _ => by simp⟩
        · simp [bit, unassigned, Change.beforeBit, p]
        · exact List.forall_mem_singleton.mpr (.inr (.inr rfl))
      simp only [List.map_append, List.map_cons]
      exact (l.append (mid.append r)).weaken (fun _ => .inr (.inl trivial))
    · rw [install_other a loc j same]
      exact (evictions ok j _ (fun _ h => h)).weaken same
  have all (js : List (Fin bs.size)) : Changes p (i ∈ js)
      (js.flatMap (s.rowBits w)) (js.flatMap (u.rowBits w)) := by
    induction js with
    | nil => exact ⟨[], rfl, rfl, by simp, by simp⟩
    | cons j js ih => exact ((row j).append ih).weaken List.mem_cons.mp
  obtain ⟨ds, old, new, allowed, hit⟩ := all (List.finRange bs.size)
  change u.pendingBits w < s.pendingBits w
  unfold pendingBits
  rw [new, old]
  exact Pending.decrease allowed (hit (List.mem_finRange i))

end Assignment

/-- Every permitted action decreases the measure independently of feasibility. -/
theorem PermittedStep.decreases {sl : SliceId bs.size} (valid : s.Valid a)
    (step : PermittedStep a w s sl) :
    Prod.Lex (· < ·) (· < ·) (step.successor.measure w) (s.measure w) := by
  obtain ⟨action, t, produced⟩ := step
  cases action with
  | place loc =>
    change s.place a w sl.bundle sl.index loc = some t at produced
    change Prod.Lex _ _ (t.measure w) _
    unfold Assignment.measure
    rw [Assignment.place_budget produced]
    exact .right _ (Assignment.place_pendingBits produced)
  | split c =>
    change s.split sl.bundle sl.index c = some t at produced
    exact .left _ _ (Nat.lt_of_succ_le (Nat.le_of_eq (Assignment.split_budget valid produced).symm))

end CloverJIT.Allocation
