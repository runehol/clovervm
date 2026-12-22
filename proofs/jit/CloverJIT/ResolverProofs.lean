import CloverJIT.Resolver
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

variable {σ : Typing T}

/-- A stack-to-stack store reads the temporary just established by its load. -/
theorem emit_reads (read : σ (a.src.storage scratch) = some a.ty) :
    TraceReads σ (ofCopies scratch a.emit) := by
  rcases a with ⟨ty, dst, src, ready⟩
  cases src with
  | saved =>
    cases dst <;> simpa [TraceReads, PhaseReads, ofCopies, PendingAssignment.emit, ofCopy,
      RegisterAccess.storage, PendingSource.storage] using read
  | program src =>
    cases dst <;> cases src <;>
      simpa [TraceReads, PhaseReads, ofCopies, PendingAssignment.emit, ofCopy, executePhase,
        RegisterAccess.storage, PendingSource.storage, ProgramLocation.storage] using read

theorem step_reads (h : ps ≠ []) (valid : ValidPending scratch ps)
    (reads : Readable scratch σ ps) :
    TraceReads σ (ofCopies scratch (step ps h).copies) := by
  have selected := reads _ (List.get_mem ps (select ps h))
  rcases valid.step_cases h with ⟨_, ready⟩ | ⟨stuck, src, found, cycle⟩
  · rw [ready]
    exact emit_reads selected
  · obtain ⟨eq, b, hb, type, source⟩ := findReader_spec (scratch := scratch) found
    have mem := (selected_perm ps (select ps h)).mem_iff.mpr (List.mem_cons_of_mem _ hb)
    have free := valid.saved_free stuck _ (List.get_mem ps (select ps h)) (scratch.saved src.1)
    rw [cycle]
    refine ⟨?_, emit_reads (a := ps.get (select ps h)) ?_⟩
    · change PhaseReads σ (ofCopy scratch src.save)
      have read := reads b mem
      rw [source, type] at read
      simpa [PhaseReads, src.save_phase, eq] using read
    · rw [executePhase_eq_lookup, save_origin, ite_eq_right free]
      exact selected

/-- Recover the original assignment for any surviving read, including fan-out. -/
private theorem survivor (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (h : ps ≠ []) (valid : ValidPending scratch ps)
    (hb : b ∈ (step ps h).remaining) :
    ∃ c ∈ ps, c.ty = b.ty ∧ c.dst.storage = b.dst.storage ∧
      c.src.storage scratch = origin (ofCopies scratch (step ps h).copies) (b.src.storage scratch) := by
  have origins := step_survivor_origins safe refl h valid
  dsimp only at origins
  have mem := List.mem_map_of_mem (f := fun c : PendingAssignment T =>
    (c.ty, c.dst.storage, origin (ofCopies scratch (step ps h).copies) (c.src.storage scratch))) hb
  rw [origins] at mem
  obtain ⟨c, hc, eq⟩ := List.mem_map.mp mem
  exact ⟨c, List.mem_of_mem_eraseIdx hc, by simpa using eq⟩

theorem remaining_reads (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (h : ps ≠ []) (valid : ValidPending scratch ps)
    (reads : Readable scratch σ ps) :
    Readable scratch (execute σ (ofCopies scratch (step ps h).copies)) (step ps h).remaining := by
  intro b hb
  obtain ⟨c, hc, type, _, src⟩ := survivor safe refl h valid hb
  rw [execute_eq_origin, ← src, ← type]
  exact reads c hc

private theorem pending_written (scratch : Scratch T) (unique : (ps.map (·.dst.storage)).Nodup)
    (hb : b ∈ ps) :
    lookup (ofPending scratch ps unique) (.program b.dst.storage) = b.src.storage scratch := by
  simp only [lookup, ofPending, List.find?_map, Function.comp_def, AnyStorage.program.injEq]
  induction ps with
  | nil => contradiction
  | cons c ps ih =>
    obtain ⟨fresh, tail⟩ := List.nodup_cons.mp unique
    rcases List.mem_cons.mp hb with rfl | mem
    · simp
    · have ne : c.dst.storage ≠ b.dst.storage :=
        fun eq => fresh (List.mem_map.mpr ⟨b, mem, eq.symm⟩)
      simp [ne]
      exact ih tail mem

private theorem pending_absent (scratch : Scratch T) (unique : (ps.map (·.dst.storage)).Nodup)
    {d : T.ProgramStorage} (absent : d ∉ ps.map (·.dst.storage)) :
    lookup (ofPending scratch ps unique) (.program d) = .program d := by
  have miss : ps.find? (fun b => decide (b.dst.storage = d)) = none := by
    simp [List.mem_map] at absent ⊢
    exact absent
  simp [lookup, ofPending, List.find?_map, Function.comp_def, miss]

theorem step_effect (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (h : ps ≠ []) (valid : ValidPending scratch ps) :
    let r := step ps h
    effect [ofPending scratch ps valid.unique] =
      effect (ofCopies scratch r.copies ++ [ofPending scratch r.remaining
        (step_unique h valid.unique)]) := by
  dsimp only
  funext d
  simp only [effect, origin_append]
  change lookup _ (.program d) = origin (ofCopies scratch (step ps h).copies)
    (lookup _ (.program d))
  by_cases written : d ∈ (step ps h).remaining.map (·.dst.storage)
  · obtain ⟨b, hb, rfl⟩ := List.mem_map.mp written
    obtain ⟨c, hc, _, dst, src⟩ := survivor safe refl h valid hb
    rw [pending_written scratch _ hb, ← dst, pending_written scratch _ hc]
    exact src
  · rw [pending_absent scratch _ written, step_program_origin h valid]
    split
    next eq =>
      rw [eq]
      exact pending_written scratch _ (List.get_mem ps (select ps h))
    next ne =>
      apply pending_absent
      rw [step_dsts] at written
      rw [((selected_perm ps (select ps h)).map _).mem_iff, List.map_cons, List.mem_cons]
      exact fun mem => mem.elim ne written

end Resolver

/-- A step expands one pending phase into sequential copies followed by
    the residual parallel phase. The incoming typing may include a live save. -/
theorem step_refines (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (h : ps ≠ []) (valid : ValidPending scratch ps) :
    let r := step ps h
    Refines [ofPending scratch ps valid.unique]
      (ofCopies scratch r.copies ++
        [ofPending scratch r.remaining (step_unique h valid.unique)]) := by
  refine ⟨Resolver.step_effect safe refl h valid, ?_, ?_⟩
  · obtain ⟨σ, reads⟩ := valid.readable
    exact ⟨σ, (ofPending_reads _).mpr reads, trivial⟩
  · intro σ legal
    have reads := (ofPending_reads _).mp legal.1
    apply (TraceReads.append_iff _ _ _).mpr
    exact ⟨Resolver.step_reads h valid reads,
      (ofPending_reads _).mpr (Resolver.remaining_reads safe refl h valid reads), trivial⟩

theorem step_preserves_valid (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (h : ps ≠ []) (valid : ValidPending scratch ps) :
    ValidPending scratch (step ps h).remaining := by
  obtain ⟨noIdentity, readiness⟩ := step_structure h valid
  refine ⟨step_unique h valid.unique, noIdentity, readiness, ?_⟩
  obtain ⟨σ, legal⟩ := (step_refines safe refl h valid).consistent
  have suffix := ((TraceReads.append_iff _ _ _).mp legal).2
  exact ⟨_, (ofPending_reads _).mp suffix.1⟩


/-- The prefix supplies any live save required by the recursive suffix. -/
theorem resolvePending_refines (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (ps : List (PendingAssignment T))
    (valid : ValidPending scratch ps) :
    Refines [ofPending scratch ps valid.unique] (ofCopies scratch (resolvePending ps)) := by
  induction ps using resolvePending.induct with
  | case1 =>
    rw [resolvePending.eq_1, dite_eq_left rfl]
    exact ⟨rfl, ⟨fun _ => none, by simp [TraceReads, PhaseReads, ofPending]⟩, fun _ _ => trivial⟩
  | case2 ps h r ih =>
    rw [resolvePending.eq_1, dite_eq_right h]
    simp only [ofCopies, List.map_append]
    exact (step_refines safe refl h valid).continue
      (ih (step_preserves_valid safe refl h valid))

theorem resolve_refines (safe : ScratchSafe interferes scratch)
    (refl : ∀ loc, interferes loc loc) (n : NormalizedTransfer T)
    (consistent : TypeConsistent [n.val]) :
    Refines (ofSchedule [n.val]) (ofCopies scratch (resolve n)) := by
  have proof := resolvePending_refines safe refl _ (initializePending_valid scratch n consistent)
  rw [ofPending_initialize] at proof
  exact proof

/-- Count storage writes, including all typed aliases of the queried destination. -/
def countWrites (scratch : Scratch T) (cs : Copies T) (d : T.ProgramStorage) : Nat :=
  ((ofCopies scratch cs).flatMap fun p => p.assignments.map (·.dst)).count (.program d)

private def programDst : AnyStorage T → Option T.ProgramStorage
  | .program d => some d
  | .scratch _ => none

def programWrites (scratch : Scratch T) (cs : Copies T) : List T.ProgramStorage :=
  ((ofCopies scratch cs).flatMap fun p => p.assignments.map (·.dst)).filterMap programDst

theorem countWrites_eq (scratch : Scratch T) (cs : Copies T) (d : T.ProgramStorage) :
    countWrites scratch cs d = (programWrites scratch cs).count d := by
  unfold countWrites programWrites
  generalize (ofCopies scratch cs).flatMap _ = dsts
  induction dsts with
  | nil => rfl
  | cons x xs ih =>
    cases x with
    | scratch => simp [List.filterMap_cons, programDst, ih]
    | program p =>
      by_cases eq : p = d <;> simp [programDst, ih, eq]

theorem programWrites_append (scratch : Scratch T) (xs ys : Copies T) :
    programWrites scratch (xs ++ ys) = programWrites scratch xs ++ programWrites scratch ys := by
  simp [programWrites, ofCopies]

private theorem emit_writes (scratch : Scratch T) (a : PendingAssignment T) :
    programWrites scratch a.emit = [a.dst.storage] := by
  rcases a with ⟨ty, dst, src, ready⟩
  cases src with
  | saved => cases dst <;> rfl
  | program loc => cases dst <;> cases loc <;> rfl

/-- A save and a stack-copy temporary contribute no program destinations.
    This includes the missing-reader fallback on malformed inputs. -/
theorem step_writes (scratch : Scratch T) (ps : List (PendingAssignment T)) (h : ps ≠ []) :
    programWrites scratch (step ps h).copies = [(ps.get (select ps h)).dst.storage] := by
  unfold step
  dsimp only
  split
  · exact emit_writes scratch _
  · split
    next src _ =>
      obtain ⟨ty, loc⟩ := src
      cases loc <;> exact emit_writes scratch _
    · exact emit_writes scratch _

theorem resolvePending_writes (scratch : Scratch T) (ps : List (PendingAssignment T)) :
    (programWrites scratch (resolvePending ps)).Perm (ps.map (·.dst.storage)) := by
  induction ps using resolvePending.induct with
  | case1 =>
    rw [resolvePending.eq_1, dite_eq_left rfl]
    exact .nil
  | case2 ps h r ih =>
    rw [resolvePending.eq_1, dite_eq_right h]
    dsimp only
    rw [programWrites_append, step_writes]
    have tail := ih
    unfold r at tail
    rw [step_dsts] at tail
    have perm := (selected_perm ps (select ps h)).map (fun a : PendingAssignment T => a.dst.storage)
    exact (tail.cons _).trans perm.symm

theorem resolve_writes (scratch : Scratch T) (n : NormalizedTransfer T) :
    (programWrites scratch (resolve n)).Perm (n.val.assignments.map (·.dst.storage)) := by
  simpa [resolve, initializePending, Function.comp_def] using
    resolvePending_writes scratch (initializePending n)

theorem resolve_countWrites (scratch : Scratch T) (n : NormalizedTransfer T)
    (d : T.ProgramStorage) :
    countWrites scratch (resolve n) d = (n.val.assignments.map (·.dst.storage)).count d := by
  rw [countWrites_eq]
  exact (resolve_writes scratch n).count_eq d

end CloverJIT
