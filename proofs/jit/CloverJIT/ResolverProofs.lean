import CloverJIT.ResolverInvariants

namespace CloverJIT

variable {T : Target} {scratch : Scratch T} {interferes : Interference T}
  {ps rest : List (PendingAssignment T)} {a b : PendingAssignment T}

theorem ScratchSafe.saved_ne_temporary (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (t u : T.AllocationType) :
    scratch.saved t ≠ scratch.temporary u := by
  intro eq
  apply safe.savedTemporary t u
  rw [eq]
  exact refl _

namespace Resolver

private theorem lookup_singleton (x : TraceAssignment T) (loc : AnyStorage T) :
    lookup ⟨[x], by simp⟩ loc = if loc = x.dst then x.src else loc := by
  by_cases eq : x.dst = loc
  · subst loc; simp [lookup]
  · simp [lookup, eq, Ne.symm eq]

/-- Even a load/store pair behaves as one assignment away from its temporary. -/
theorem emit_origin (scratch : Scratch T) (a : PendingAssignment T) (loc : AnyStorage T)
    (away : loc ≠ .scratch (scratch.temporary a.ty)) :
    origin (ofCopies scratch a.emit) loc =
      if loc = .program a.dst.storage then a.src.storage scratch else loc := by
  rcases a with ⟨ty, dst, src, ready⟩
  cases src with
  | saved =>
    cases dst <;> simp [PendingAssignment.emit, origin, ofCopies, ofCopy, lookup_singleton,
      ProgramLocation.storage, PendingSource.storage, RegisterAccess.storage] <;> try rfl
  | program src =>
    cases dst <;> cases src <;> simp [PendingAssignment.emit, origin, ofCopies, ofCopy, lookup_singleton,
      ProgramLocation.storage, PendingSource.storage, RegisterAccess.storage] <;> try rfl
    split <;> simp_all

theorem save_origin (scratch : Scratch T) (src : CycleSource T) (loc : AnyStorage T) :
    lookup (ofCopy scratch src.save) loc =
      if loc = .scratch (scratch.saved src.1) then .program src.2.storage else loc := by
  obtain ⟨ty, access⟩ := src
  cases access <;> simp [CycleSource.save, ofCopy, lookup_singleton, RegisterAccess.storage,
    ProgramLocation.storage] <;> rfl

private theorem cycle_origin (scratch : Scratch T) (a : PendingAssignment T)
    (src : CycleSource T) (rest : List (PendingAssignment T)) (loc : AnyStorage T)
    (away : loc ≠ .scratch (scratch.temporary a.ty)) :
    origin (ofCopies scratch (breakCycle a rest src).copies) loc =
      lookup (ofCopy scratch src.save)
        (if loc = .program a.dst.storage then a.src.storage scratch else loc) := by
  change lookup _ (origin (ofCopies scratch a.emit) loc) = _
  rw [emit_origin scratch _ _ away]

/-- On program storage the step writes exactly the selected assignment. -/
theorem step_program_origin (h : ps ≠ []) (valid : ValidPending scratch ps)
    (d : T.ProgramStorage) :
    let a := ps.get (select ps h)
    origin (ofCopies scratch (step ps h).copies) (.program d) =
      if d = a.dst.storage then a.src.storage scratch else .program d := by
  dsimp only
  rcases valid.step_cases h with ⟨_, ready⟩ | ⟨stuck, src, _, cycle⟩
  · rw [ready]
    have eq := emit_origin scratch (ps.get (select ps h)) (.program d) (by simp)
    simp only [AnyStorage.program.injEq] at eq
    exact eq
  · have free := valid.saved_free stuck _ (List.get_mem ps (select ps h)) (scratch.saved src.1)
    rw [cycle, cycle_origin scratch _ _ _ _ (by simp), save_origin]
    simp only [AnyStorage.program.injEq]
    split <;> simp_all

private theorem away_temporary (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (b : PendingAssignment T) (ty : T.AllocationType) :
    b.src.storage scratch ≠ .scratch (scratch.temporary ty) := by
  cases b.src <;> simp [PendingSource.storage, safe.saved_ne_temporary refl]

private theorem ready_origin (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (valid : ValidPending scratch (a :: rest))
    (ready : a.ready = true) (hb : b ∈ rest) :
    origin (ofCopies scratch a.emit) ((redirected a.readySubstitution b).src.storage scratch) =
      b.src.storage scratch := by
  have absent := (valid.readiness a List.mem_cons_self).mp ready b (List.mem_cons_of_mem a hb)
  rw [emit_origin scratch _ _ (away_temporary safe refl _ _)]
  cases sub : a.readySubstitution with
  | none => exact ite_eq_right absent
  | some r =>
    have fits := a.readySubstitution_fits scratch r sub
    cases r with
    | save old =>
      unfold PendingAssignment.readySubstitution at sub
      split at sub <;> cases sub
    | reuseLoad slot dst =>
      simp only [Substitution.Fits] at fits
      rw [redirected, PendingAssignment.redirect_src]
      split
      next hit =>
        have eq : (Substitution.reuseLoad slot dst).replacement.storage scratch =
            .program a.dst.storage := congrArg AnyStorage.program fits.2
        rw [eq, ite_eq_left rfl]
        exact fits.1.symm.trans hit.2.symm
      · simp

private theorem saved_origin (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (valid : ValidPending scratch (a :: rest))
    (stuck : ∀ c ∈ a :: rest, c.ready = false) {src : CycleSource T}
    (found : findReader rest a.dst.storage = some src) (hb : b ∈ rest) :
    origin (ofCopies scratch (breakCycle a rest src).copies)
      ((b.redirect src.substitution).src.storage scratch) = b.src.storage scratch := by
  have free := valid.saved_free stuck b (List.mem_cons_of_mem _ hb) (scratch.saved src.1)
  have eq := (findReader_spec (scratch := scratch) found).1
  rw [cycle_origin scratch _ _ _ _ (away_temporary safe refl _ _),
    valid.redirect_save found hb, save_origin, eq]
  by_cases hit : b.src.storage scratch = .program a.dst.storage
  · simp [hit]
  · simp [hit, free]

private theorem surviving_reads {ty : T.AllocationType} (copies : Copies T)
    (sub : Option (Substitution T ty)) (a : PendingAssignment T)
    (agree : ∀ b ∈ rest, origin (ofCopies scratch copies)
      ((redirected sub b).src.storage scratch) = b.src.storage scratch) :
    (remaining a rest sub).map (fun c =>
      (c.ty, c.dst.storage, origin (ofCopies scratch copies) (c.src.storage scratch))) =
    rest.map (fun b => (b.ty, b.dst.storage, b.src.storage scratch)) := by
  rw [remaining_eq scratch, List.map_map]
  apply List.map_congr_left
  intro b hb
  simp only [Function.comp_apply, redirected_type, redirected_dst, agree b hb]

/-- Trace remaining reads back through the step. Their types, destinations
    and incoming origins match the survivors in their original order. -/
theorem step_survivor_origins (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (h : ps ≠ []) (valid : ValidPending scratch ps) :
    let r := step ps h
    r.remaining.map (fun c =>
      (c.ty, c.dst.storage, origin (ofCopies scratch r.copies) (c.src.storage scratch))) =
    (ps.eraseIdx (select ps h).val).map (fun b => (b.ty, b.dst.storage, b.src.storage scratch)) := by
  have perm := selected_perm ps (select ps h)
  have v := valid.perm perm
  dsimp only
  rcases valid.step_cases h with ⟨ready, eq⟩ | ⟨stuck, src, found, eq⟩
  · rw [eq]
    exact surviving_reads _ _ _ (fun _ hb => ready_origin safe refl v ready hb)
  · rw [eq]
    have blocked := fun b hb => stuck b (perm.mem_iff.mpr hb)
    exact surviving_reads _ (some src.substitution) _
      (fun _ hb => saved_origin safe refl v blocked found hb)

end Resolver
end CloverJIT
