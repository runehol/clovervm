import CloverJIT.Allocation.Splittability
import CloverJIT.Allocation.ValidityProofs

namespace CloverJIT.Allocation

variable {T : Target} {ty : T.AllocationType} {s : Slice T ty}
  {os : List (Occurrence T ty)} {out : Option Position}

private theorem even_order (o : Occurrence T ty) : o.orderPosition % 2 = 0 := by
  cases k : o.kind <;> simp only [Occurrence.orderPosition, k, next, early, Position] <;> omega

/-- The partition fixes the length of every selected sublist, even when
    multiple empty slices share the same index. -/
private theorem bounds {ss : List (Slice T ty)} {lo hi : Nat}
    (indices : lo :: ss.map Slice.endIdx = ss.map Slice.beginIdx ++ [hi])
    (ordered : ∀ x ∈ ss, x.beginIdx ≤ x.endIdx) :
    lo ≤ hi ∧ ∀ x ∈ ss, x.endIdx ≤ hi := by
  induction ss generalizing lo with
  | nil => simp at indices; simp [indices]
  | cons x xs ih =>
    simp only [List.map_cons, List.cons_append, List.cons.injEq] at indices
    obtain ⟨rfl, eq⟩ := indices
    obtain ⟨le, rest⟩ := ih eq (fun y hy => ordered y (by simp [hy]))
    exact ⟨Nat.le_trans (ordered x (by simp)) le, List.forall_mem_cons.mpr ⟨le, rest⟩⟩

private theorem member_info {ss : List (Slice T ty)} (mem : (s, out) ∈ Slice.withOutgoing ss) :
    s ∈ ss ∧ ∃ pre post, ss = pre ++ s :: post ∧
      s.outgoing (post.head?.bind Slice.incoming) = out := by
  induction ss with
  | nil => contradiction
  | cons x xs ih =>
    rcases List.mem_cons.mp mem with h | h
    · obtain ⟨rfl, rfl⟩ := Prod.mk.inj h
      exact ⟨by simp, [], xs, rfl, rfl⟩
    · obtain ⟨hs, pre, post, eq, ho⟩ := ih h
      exact ⟨List.mem_cons_of_mem _ hs, x :: pre, post, by rw [eq]; rfl, ho⟩

private def Minimum (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) :=
  ∃ o, s.selected os = [o] ∧ s.coverage os out = [o.minimumCoverage]

/-- When the structural witness exists it is usable as soon as the slice is
    unassigned. When absent, it rules out every legal cut. -/
private def Correct (s : Slice T ty) (os : List (Occurrence T ty)) (out : Option Position) :
    Option Cut → Prop
  | some c => s.location = none → s.LegalCut os out c
  | none => (∀ c, ¬ s.LegalCut os out c) ∧ (s.beginIdx < s.endIdx → Minimum s os out)

private theorem empty_correct (eq : s.beginIdx = s.endIdx) {p q : Position}
    (inc : s.incoming = some p) (ho : out = some q) (even : p % 2 = 0) :
    Correct s os out (s.findCut os out) := by
  simp only [Slice.findCut, eq, inc, ho, ite_true]
  split
  · rename_i lt
    intro un
    simp [Slice.LegalCut, un, eq, inc, lt, even]
  · rename_i small
    refine ⟨?_, by intro h; exact False.elim ((Nat.ne_of_lt h) eq)⟩
    rintro ⟨k, tr⟩ h
    obtain ⟨_, lo, hi, rule⟩ := h
    change s.beginIdx ≤ k at lo
    change k ≤ s.endIdx at hi
    have e : k = s.endIdx := by omega
    cases tr <;> simp [e, eq, inc, Option.any, Position] at rule
    unfold Position at even small
    omega

-- Avoid the classical cancellation lemmas in the default simp set.
private theorem not_succ (n : Nat) : n ≠ n + 1 := Nat.ne_of_lt (Nat.lt_succ_self _)

private theorem singleton_blocked {o : Occurrence T ty} (len : s.endIdx = s.beginIdx + 1)
    (get : os[s.beginIdx]? = some o)
    (left : s.incoming.any (· < o.orderPosition) = false)
    (right : out.any (o.orderPosition < ·) = false) :
    ∀ c, ¬ s.LegalCut os out c := by
  rintro ⟨k, tr⟩ ⟨_, lo, hi, rule⟩
  change s.beginIdx ≤ k at lo
  change k ≤ s.endIdx at hi
  cases tr with
  | none => simp only at rule; omega
  | some r =>
    rcases (show k = s.beginIdx ∨ k = s.endIdx by omega) with e | e
    · cases inc : s.incoming <;>
        simp [-Nat.left_eq_add, not_succ, e, len, inc, get, Option.any, Position] at rule left
      omega
    · cases ho : out <;>
        simp [-Nat.add_eq_left, e, len, ho, get, Option.any, Position] at rule right
      omega

private theorem singleton_correct {o : Occurrence T ty} (len : s.endIdx = s.beginIdx + 1)
    (get : os[s.beginIdx]? = some o) (xs : s.selected os = [o])
    (first : (s.incoming = none ∧ o.kind = .defn) ∨
      (∃ p, s.incoming = some p ∧ o.kind = .use ∧ p ≤ o.orderPosition))
    (strict : ∀ p q, s.incoming = some p → out = some q → p < q) :
    Correct s os out (s.findCut os out) := by
  simp only [Slice.findCut, len, not_succ,
    Nat.lt_irrefl, ite_false, get, Option.bind_some]
  by_cases left : s.incoming.any (· < o.orderPosition) = true
  · have kind : o.kind = .use := by
      rcases first with ⟨inc, _⟩ | ⟨_, _, hk, _⟩
      · simp [inc] at left
      · exact hk
    rw [ite_eq_left left]
    intro un
    simp [-Nat.left_eq_add, not_succ, Slice.LegalCut, un, len, get, left, kind, even_order]
  rw [ite_eq_right left]
  by_cases right : out.any (o.orderPosition < ·) = true
  · rw [ite_eq_left right]
    intro un
    simp [-Nat.add_eq_left, Slice.LegalCut, un, len, get, right, even_order]
  rw [ite_eq_right right]
  refine ⟨singleton_blocked len get (by simpa using left) (by simpa using right), ?_⟩
  intro _
  refine ⟨o, xs, ?_⟩
  rcases first with ⟨inc, hk⟩ | ⟨p, inc, hk, le⟩
  · cases ho : out with
    | none => simp [Slice.coverage, Slice.runs, xs, inc, Run.scan, Run.interval, Run.defined,
        Run.extend, Origin.start, Occurrence.minimumCoverage, hk]
    | some q =>
      have le : q ≤ next o.position := by
        simpa [ho, Option.any, Occurrence.orderPosition, hk] using right
      simp [Slice.coverage, Slice.runs, xs, inc, Run.scan, Run.interval, Run.defined,
        Run.extend, Origin.start, Occurrence.minimumCoverage, hk, Nat.max_eq_left le]
  · have eq : p = o.orderPosition := Nat.le_antisymm le (by simpa [inc, Option.any] using left)
    have stop : out = none := by
      cases ho : out with
      | none => rfl
      | some q =>
        have lt := strict p q inc ho
        simp [ho, Option.any, ← eq] at right
        exact absurd lt (Nat.not_lt.mpr right)
    simp [Occurrence.orderPosition, hk] at eq
    simp [Slice.coverage, Slice.runs, xs, inc, Run.scan, Run.interval, Run.extend, Origin.start,
      Occurrence.minimumCoverage, hk, stop, eq, Nat.max_eq_right (Nat.le_succ_of_le (early_le _))]

private theorem multiple_correct {x y : Occurrence T ty}
    (many : s.beginIdx + 1 < s.endIdx)
    (getX : os[s.beginIdx]? = some x) (getY : os[s.beginIdx + 1]? = some y)
    (le : x.orderPosition ≤ y.orderPosition) :
    Correct s os out (s.findCut os out) := by
  have ne : s.beginIdx ≠ s.endIdx := by omega
  simp only [Slice.findCut, ne, many, ite_false, ite_true, getY, Option.map_some]
  intro un
  cases k : y.kind <;>
    simp [-Nat.add_eq_left, Slice.LegalCut, un, k, many, Nat.le_of_lt many, Nat.ne_of_lt many,
      even_order, getX, getY, le, Option.any]

namespace ValidPartition

variable {b : Bundle T} {ss : List (Slice T b.allocationType)}
  {x : Slice T b.allocationType}

private theorem correct (h : ValidPartition b ss) (mem : (x, out) ∈ Slice.withOutgoing ss) :
    Correct x b.occurrences out (x.findCut b.occurrences out) := by
  obtain ⟨hx, pre, post, eq, ho⟩ := member_info mem
  obtain ⟨le, parity⟩ := h.2.2.2.1 x hx
  have hi := (bounds h.2.1 (fun y hy => (h.2.2.2.1 y hy).1)).2 x hx
  have len : (x.selected b.occurrences).length = x.endIdx - x.beginIdx := by
    simp only [Slice.selected, List.length_take, List.length_drop]
    omega
  have first := h.firstGroup mem
  cases xs : x.selected b.occurrences with
  | nil =>
    simp only [xs, List.length_nil] at len
    simp only [xs] at first
    obtain ⟨p, hp⟩ := Option.isSome_iff_exists.mp first.1
    obtain ⟨q, hq⟩ := Option.isSome_iff_exists.mp first.2
    exact empty_correct (by omega) hp hq (parity p (by simp [hp]))
  | cons u us =>
    have get : b.occurrences[x.beginIdx]? = some u := by
      have head := congrArg List.head? xs
      simp only [xs, List.length_cons] at len
      simpa [Slice.selected, List.head?_take, List.head?_drop,
        show x.endIdx - x.beginIdx ≠ 0 by omega] using head
    cases us with
    | nil =>
      simp only [xs, List.length_cons, List.length_nil] at len
      simp only [xs] at first
      refine singleton_correct (by omega) get xs first ?_
      intro p q inc hq
      rw [eq] at h
      cases post with
      | nil => simp [Slice.outgoing, inc, hq] at ho
      | cons y ys => exact h.strictEndpoints inc (ho.trans hq)
    | cons v vs =>
      simp only [xs, List.length_cons] at len
      have many : x.beginIdx + 1 < x.endIdx := by omega
      have getV : b.occurrences[x.beginIdx + 1]? = some v := by
        have second := congrArg (fun l => l[1]?) xs
        simpa [Slice.selected, List.getElem?_take, List.getElem?_drop,
          show 1 < x.endIdx - x.beginIdx by omega] using second
      have sorted := (List.pairwise_flatMap.mp h.2.2.2.2.2).1 x hx
      simp only [Slice.positions, xs, List.map_cons] at sorted
      exact multiple_correct many get getV
        ((List.pairwise_cons.mp (List.pairwise_append.mp sorted).2.1).1 _ (by simp))

/-- The fallback returns a permitted cut whenever it succeeds on a pending slice. -/
theorem findCut_legal (h : ValidPartition b ss) (mem : (x, out) ∈ Slice.withOutgoing ss)
    (pending : x.location = none) {c : Cut} (found : x.findCut b.occurrences out = some c) :
    x.LegalCut b.occurrences out c := by
  have spec := h.correct mem
  rw [found] at spec
  exact spec pending

theorem splittable_iff (h : ValidPartition b ss) (mem : (x, out) ∈ Slice.withOutgoing ss)
    (pending : x.location = none) :
    x.splittable b.occurrences out = true ↔ ∃ c, x.LegalCut b.occurrences out c := by
  constructor
  · intro yes
    obtain ⟨c, found⟩ := Option.isSome_iff_exists.mp yes
    exact ⟨c, h.findCut_legal mem pending found⟩
  · rintro ⟨c, legal⟩
    unfold Slice.splittable
    cases found : x.findCut b.occurrences out with
    | some => rfl
    | none =>
      have spec := h.correct mem
      rw [found, Correct] at spec
      exact False.elim (spec.1 c legal)

/-- Assigned slices keep the same structural classification. Minimum
    coverage alone does not imply unsplittability. -/
theorem unsplittable_minimum (h : ValidPartition b ss) (mem : (x, out) ∈ Slice.withOutgoing ss)
    (nonempty : x.beginIdx < x.endIdx) (no : x.splittable b.occurrences out = false) :
    ∃ o, x.selected b.occurrences = [o] ∧ x.coverage b.occurrences out = [o.minimumCoverage] := by
  have spec := h.correct mem
  have absent : x.findCut b.occurrences out = none := by simpa [Slice.splittable] using no
  rw [absent, Correct] at spec
  exact spec.2 nonempty

end ValidPartition
end CloverJIT.Allocation
