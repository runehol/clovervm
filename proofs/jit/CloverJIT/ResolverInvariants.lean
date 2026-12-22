import CloverJIT.ResolverStep

namespace CloverJIT

variable {T : Target} {scratch : Scratch T} {ps : List (PendingAssignment T)}

theorem PendingAssignment.readySubstitution_fits (scratch : Scratch T) (a : PendingAssignment T) :
    ∀ r ∈ a.readySubstitution, r.Fits scratch a := by
  unfold readySubstitution
  split
  next dst slot hd hs =>
    simp only [Option.mem_def, Option.some.injEq, forall_eq', Substitution.Fits, hd, hs]
    exact ⟨rfl, rfl⟩
  · simp

/-- Valid steps have only two cases. The missing-reader fallback is unreachable. -/
theorem ValidPending.step_cases (valid : ValidPending scratch ps) (h : ps ≠ []) :
    let a := ps.get (select ps h)
    let rest := ps.eraseIdx (select ps h).val
    (a.ready = true ∧ step ps h = emitReady a rest) ∨
      ((∀ b ∈ ps, b.ready = false) ∧ ∃ src,
        findReader rest a.dst.storage = some src ∧ step ps h = breakCycle a rest src) := by
  dsimp only
  cases ready : (ps.get (select ps h)).ready with
  | true => exact .inl ⟨rfl, by simp only [step, ready, ↓reduceIte]⟩
  | false =>
    obtain ⟨src, found⟩ := valid.selected_reader h ready
    refine .inr ⟨select_blocked h ready, src, found, ?_⟩
    simp only [step, ready, Bool.false_eq_true, ↓reduceIte, found]

theorem step_structure (h : ps ≠ []) (valid : ValidPending scratch ps) :
    let qs := (step ps h).remaining
    (∀ b ∈ qs, b.src.storage scratch ≠ .program b.dst.storage) ∧
    (∀ b ∈ qs, b.ready = true ↔ ∀ c ∈ qs, c.src.storage scratch ≠ .program b.dst.storage) := by
  have v := valid.perm (selected_perm ps (select ps h))
  dsimp only
  rcases valid.step_cases h with ⟨_, ready⟩ | ⟨_, src, found, cycle⟩
  · rw [ready]
    have fits := (ps.get (select ps h)).readySubstitution_fits scratch
    exact ⟨remaining_noIdentity v fits, remaining_readiness v fits⟩
  · rw [cycle]
    have fits : ∀ r ∈ some src.substitution, r.Fits scratch (ps.get (select ps h)) := by
      simpa using (CycleSource.fits (scratch := scratch) found)
    exact ⟨remaining_noIdentity v fits, remaining_readiness v fits⟩

end CloverJIT
