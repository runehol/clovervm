import CloverJIT.Inference

namespace CloverJIT

variable {T : Target} {a b t : Trace T} {r σ : Typing T}

theorem Extends.trans {τ : Typing T} (h : Extends σ τ) (next : Extends τ r) :
    Extends σ r :=
  fun loc ty read => h loc ty (next loc ty read)

theorem refines_iff_requirements :
    Refines a b ↔ effect a = effect b ∧
      ∃ ra rb, inferTypes a = some ra ∧ inferTypes b = some rb ∧ Extends ra rb := by
  constructor
  · rintro ⟨eq, valid, preserve⟩
    obtain ⟨ra, ha⟩ := Option.isSome_iff_exists.mp ((inferTypes_isSome_iff a).mpr valid)
    have legal := preserve ra (inferTypes_minimum ha).1
    obtain ⟨rb, hb, ext⟩ := (inferTypes_correct b ra).mpr legal
    exact ⟨eq, ra, rb, ha, hb, ext⟩
  · rintro ⟨eq, ra, rb, ha, hb, ext⟩
    obtain ⟨legal, least⟩ := inferTypes_minimum ha
    exact ⟨eq, ⟨ra, legal⟩, fun τ reads =>
      (inferTypes_correct b τ).mp ⟨rb, hb, (least τ reads).trans ext⟩⟩

theorem scratchIndependent_iff :
    ScratchIndependent t ↔ ∃ r, inferTypes t = some r ∧ ScratchUntyped r := by
  constructor
  · rintro ⟨τ, empty, reads⟩
    obtain ⟨req, h, ext⟩ := (inferTypes_correct t τ).mpr reads
    refine ⟨req, h, ?_⟩
    intro loc outside
    cases hit : req loc with
    | none => rfl
    | some ty => exact (ext loc ty hit).symm.trans (empty loc outside)
  · rintro ⟨req, h, empty⟩
    exact ⟨req, empty, (inferTypes_minimum h).1⟩

def MentionsStorage (t : Trace T) (loc : T.AnyStorage) : Prop :=
  ∃ p ∈ t, ∃ x ∈ p.assignments, x.src = loc ∨ x.dst = loc

def Mentions (t : Trace T) (p : T.ProgramStorage) := MentionsStorage t (T.embed p)

def ValidSequence (interferes : Interference T) (s : Sequence T) : Prop :=
  TypeConsistent s ∧ CompatibleStorage interferes (Mentions (ofSchedule s))

-- If a cell ends untyped, the last phase could neither have written nor
-- read it. Peel off phases to recover the same fact at entry.
private theorem untyped_untouched (reads : TraceReads σ t) (loc : T.AnyStorage)
    (empty : execute σ t loc = none) : σ loc = none ∧ ¬ MentionsStorage t loc := by
  induction t generalizing σ with
  | nil => exact ⟨empty, by simp [MentionsStorage]⟩
  | cons p rest ih =>
    obtain ⟨first, later⟩ := reads
    obtain ⟨untyped, untouched⟩ := ih later empty
    rw [executePhase_eq_lookup] at untyped
    unfold lookup at untyped
    split at untyped
    next x hit =>
      rw [first x (List.mem_of_find?_eq_some hit)] at untyped
      cases untyped
    next miss =>
      refine ⟨untyped, ?_⟩
      rintro ⟨q, hq, x, hx, use⟩
      rcases List.mem_cons.mp hq with rfl | mem
      · rcases use with read | write
        · rw [← read, first x hx] at untyped
          cases untyped
        · simp at miss
          exact miss x hx write
      · exact untouched ⟨q, mem, x, hx, use⟩

theorem TraceReads.mentions_typed (reads : TraceReads σ t) {loc : T.AnyStorage}
    (used : MentionsStorage t loc) : (execute σ t loc).isSome = true := by
  cases h : execute σ t loc with
  | none => exact ((untyped_untouched reads loc h).2 used).elim
  | some => rfl

private theorem execute_untouched (loc : T.AnyStorage) (unused : ¬ MentionsStorage t loc) :
    execute σ t loc = σ loc := by
  induction t generalizing σ with
  | nil => rfl
  | cons p rest ih =>
    have tail : ¬ MentionsStorage rest loc := by
      rintro ⟨q, hq, x, hx, use⟩
      exact unused ⟨q, List.mem_cons_of_mem _ hq, x, hx, use⟩
    have miss : p.assignments.find? (fun x => decide (x.dst = loc)) = none := by
      simp
      exact fun x hx eq => unused ⟨p, by simp, x, hx, .inr eq⟩
    change execute (executePhase σ p) rest loc = σ loc
    rw [ih tail, executePhase_eq_lookup]
    simp [lookup, miss]

-- Minimality is needed only for the reverse implication. Erasing the
-- type of an unused cell still permits all reads, so it had no demand.
theorem mentions_iff_typed (h : inferTypes t = some r) (loc : T.AnyStorage) :
    MentionsStorage t loc ↔ (execute r t loc).isSome = true := by
  obtain ⟨reads, least⟩ := inferTypes_minimum h
  refine ⟨reads.mentions_typed, ?_⟩
  intro typed
  have : Decidable (MentionsStorage t loc) := by unfold MentionsStorage; infer_instance
  apply Decidable.byContradiction
  intro unused
  let cleared : Typing T := fun x => if x = loc then none else r x
  have legal : TraceReads cleared t := by
    apply reads.of_sources
    intro p hp x hx
    have ne : x.src ≠ loc := fun eq => unused ⟨p, hp, x, hx, .inl eq⟩
    simp [cleared, ne]
  rw [execute_untouched loc unused] at typed
  obtain ⟨ty, hit⟩ := Option.isSome_iff_exists.mp typed
  have bad := least cleared legal loc ty hit
  simp [cleared] at bad

theorem mentions_iff_origin_typed (h : inferTypes t = some r) (loc : T.AnyStorage) :
    MentionsStorage t loc ↔ (r (origin t loc)).isSome = true := by
  rw [mentions_iff_typed h, execute_eq_origin]

theorem Refines.locations (h : Refines a b) (p : T.ProgramStorage) :
    Mentions b p → Mentions a p := by
  obtain ⟨req, inferred⟩ := Option.isSome_iff_exists.mp ((inferTypes_isSome_iff a).mpr h.2.1)
  obtain ⟨reads, same⟩ := h.types req (inferTypes_minimum inferred).1
  intro used
  apply (mentions_iff_typed inferred _).mpr
  rw [same p]
  exact reads.mentions_typed used

theorem compatible_of_subset {interferes : Interference T}
    {input output : T.ProgramStorage → Prop}
    (h : CompatibleStorage interferes input) (sub : ∀ loc, output loc → input loc) :
    CompatibleStorage interferes output :=
  fun a b ha hb => h a b (sub a ha) (sub b hb)

theorem Refines.compatible (h : Refines a b) {interferes : Interference T}
    (compatible : CompatibleStorage interferes (Mentions a)) :
    CompatibleStorage interferes (Mentions b) :=
  compatible_of_subset compatible h.locations

end CloverJIT
