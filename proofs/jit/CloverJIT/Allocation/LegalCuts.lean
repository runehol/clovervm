import CloverJIT.Allocation.Split

namespace CloverJIT.Allocation.Slice

variable {T : Target} {ty : T.AllocationType}

/-- Bound the search at one index by its neighbours. A definition on the
    right starts a new value, so even a large gap needs no position search. -/
private def points (s : Slice T ty) (os : List (Occurrence T ty))
    (out : Option Position) (i : Nat) : List Position :=
  let start := if i = s.beginIdx then s.incoming.map (· + 1)
    else os[i - 1]?.map (·.orderPosition)
  let stop := if i = s.endIdx then out
    else os[i]?.bind fun o => if o.kind == .use then some (o.orderPosition + 1) else none
  match start, stop with
  | some lo, some hi =>
    let first := lo + lo % 2
    List.range' first ((hi + 1 - first) / 2) 2
  | _, _ => []

private def candidates (s : Slice T ty) (os : List (Occurrence T ty))
    (out : Option Position) (i : Nat) : List Cut :=
  ⟨i, none⟩ :: (points s os out i).map (fun p => ⟨i, some p⟩)

/-- Exhaustive search uses the same legality check as Assignment.split.
    The reference strategy only needs findCut. -/
def legalCuts (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) :
    List Cut :=
  ((List.range' s.beginIdx (s.endIdx + 1 - s.beginIdx)).flatMap
    (candidates s os out)).filter fun c => decide (s.LegalCut os out c)

variable {s : Slice T ty} {os : List (Occurrence T ty)} {out : Option Position}

private theorem mem_even_range {lo hi p : Nat} (lower : lo ≤ p) (upper : p < hi)
    (even : p % 2 = 0) :
    p ∈ List.range' (lo + lo % 2) ((hi + 1 - (lo + lo % 2)) / 2) 2 := by
  rw [List.mem_range']
  exact ⟨(p - (lo + lo % 2)) / 2, by omega, by omega⟩

private theorem covers {i p : Nat} (h : s.LegalCut os out ⟨i, some p⟩) :
    p ∈ points s os out i := by
  simp only [LegalCut, Option.any_eq_true, decide_eq_true_eq, Bool.and_eq_true,
    beq_iff_eq] at h
  obtain ⟨_, _, _, even, left, right⟩ := h
  unfold points
  split at left <;> split at right <;>
    obtain ⟨l, hl, lower⟩ := left <;> obtain ⟨r, hr, upper⟩ := right <;>
    simp_all <;> apply mem_even_range <;> first | assumption | exact Nat.lt_succ_of_le upper.2

theorem mem_legalCuts {c : Cut} : c ∈ s.legalCuts os out ↔ s.LegalCut os out c := by
  simp only [legalCuts, List.mem_filter, decide_eq_true_eq, List.mem_flatMap, List.mem_range'_1]
  refine ⟨And.right, fun h => ⟨?_, h⟩⟩
  refine ⟨c.index, ⟨h.2.1, ?_⟩, ?_⟩
  · have := h.2.2.1
    omega
  · match c with
    | ⟨i, none⟩ => exact .head _
    | ⟨i, some p⟩ => exact .tail _ (List.mem_map.mpr ⟨p, covers h, rfl⟩)

theorem legalCuts_nodup : (s.legalCuts os out).Nodup := by
  apply List.Pairwise.filter
  rw [List.pairwise_flatMap]
  constructor
  · intro i _
    simp only [candidates, List.pairwise_cons, List.pairwise_map, List.mem_map]
    constructor
    · rintro _ ⟨p, _, rfl⟩
      simp
    · unfold points
      dsimp only
      split <;> try exact .nil
      apply (List.pairwise_lt_range' 2).imp
      intro x y h eq
      exact (Nat.ne_of_lt h) (by simpa using eq)
  · apply (List.pairwise_lt_range' 1).imp
    intro i j lt x hx y hy eq
    have idx (k : Nat) (c : Cut) (hc : c ∈ candidates s os out k) : c.index = k := by
      simp only [candidates, List.mem_cons, List.mem_map] at hc
      rcases hc with rfl | ⟨_, _, rfl⟩ <;> rfl
    exact (Nat.ne_of_lt lt) ((idx i x hx).symm.trans ((congrArg Cut.index eq).trans (idx j y hy)))

end CloverJIT.Allocation.Slice
