import CloverJIT.ResolverInvariants
import CloverJIT.CompositionProofs

namespace CloverJIT

variable {cls : RegisterClass} {ps : List (PendingAssignment cls)}

def pendingPhase (ps : List (PendingAssignment cls)) : CopyProvenance cls :=
  ps.map fun a => ⟨a.dst.embed, a.src⟩

def pendingEffect (ps : List (PendingAssignment cls)) : ClassEffect cls :=
  fun dst => lookup (pendingPhase ps) dst.embed

theorem pendingEffect_absent {dst : ProgramLocation cls}
    (absent : dst ∉ ps.map PendingAssignment.dst) : pendingEffect ps dst = dst.embed := by
  apply lookup_of_not_mem
  simpa [pendingPhase, Function.comp_def] using absent

theorem pendingEffect_written (unique : (ps.map PendingAssignment.dst).Nodup)
    {a : PendingAssignment cls} (ha : a ∈ ps) : pendingEffect ps a.dst = a.src := by
  induction ps with
  | nil => contradiction
  | cons b tail ih =>
    obtain ⟨absent, nd⟩ := List.nodup_cons.mp unique
    rcases List.mem_cons.mp ha with rfl | hm
    · simp [pendingEffect, pendingPhase, lookup]
    · have ne : b.dst ≠ a.dst := fun eq => absent (List.mem_map.mpr ⟨a, hm, eq.symm⟩)
      simpa [pendingEffect, pendingPhase, lookup, ne] using ih nd hm

namespace Resolver

variable {a : PendingAssignment cls} {rest : List (PendingAssignment cls)}

private theorem lookup_singleton (dst src loc : AnyLocation cls) :
    lookup [⟨dst, src⟩] loc = if loc = dst then src else loc := by
  by_cases eq : dst = loc
  · subst loc; simp [lookup]
  · simp [lookup, eq, Ne.symm eq]

/-- Even a stack-to-stack pair behaves as one assignment for any query
    other than the local temporary. -/
theorem emit_origin (a : PendingAssignment cls) (loc : AnyLocation cls)
    (safe : loc ≠ .reg (.inr .temporary)) :
    origin (a.emit.map copyPhase) loc = if loc = a.dst.embed then a.src else loc := by
  rcases a with ⟨dst, src, ready⟩
  cases dst <;> cases src <;>
    simp [PendingAssignment.emit, ProgramLocation.embed, origin, copyPhase, lookup_singleton,
      safe] <;> try rfl
  rename_i dstSlot srcSlot
  by_cases hit : loc = .stack dstSlot <;> simp [hit]

theorem save_origin (dst : ProgramLocation cls) (loc : AnyLocation cls) :
    lookup (copyPhase (saveDestination dst)) loc =
      if loc = .reg (.inr .saved) then dst.embed else loc := by
  cases dst <;> simp [saveDestination, copyPhase, lookup_singleton, ProgramLocation.embed]

def emitted (a : PendingAssignment cls) :=
  if a.ready then a.emit else saveDestination a.dst :: a.emit

theorem emitted_origin (a : PendingAssignment cls) (loc : AnyLocation cls)
    (safe : loc ≠ .reg (.inr .temporary)) :
    origin ((emitted a).map copyPhase) loc =
      let beforeSave := if loc = a.dst.embed then a.src else loc
      if a.ready then beforeSave
      else if beforeSave = .reg (.inr .saved) then a.dst.embed else beforeSave := by
  cases h : a.ready with
  | true => simpa [emitted, h] using emit_origin a loc safe
  | false =>
    simp only [emitted, h, Bool.false_eq_true, ↓reduceIte, List.map_cons]
    change lookup (copyPhase (saveDestination a.dst)) (origin (a.emit.map copyPhase) loc) = _
    rw [save_origin, emit_origin a loc safe]

-- The chosen write has disappeared from the residual phase. Tracing it
-- through this step must therefore give its original source.
theorem selected_origin (free : a.ready = false → a.src ≠ .reg (.inr .saved)) :
    origin ((emitted a).map copyPhase) a.dst.embed = a.src := by
  rw [emitted_origin a _ (embed_ne_scratch _ _)]
  cases h : a.ready with
  | true => simp
  | false => simp [free h]

/-- Trace a surviving source through the copies that justified its redirection. -/
theorem survivor_origin (v : ValidPending (a :: rest))
    (blocked : a.ready = false → ∀ b ∈ a :: rest, b.ready = false)
    {b : PendingAssignment cls} (hb : b ∈ rest) :
    origin ((emitted a).map copyPhase) (redirected a b.src) = b.src := by
  have mem := List.mem_cons_of_mem a hb
  rw [emitted_origin a _ (redirected_noTemporary a (v.noTemporary b mem))]
  cases h : a.ready with
  | true =>
    have absent := (v.readiness a (by simp)).mp h b mem
    rcases redirected_ready h b.src with eq | ⟨src, eq⟩
    · simp [eq, absent]
    · rw [eq]; simp [src]
  | false =>
    have free := v.saved_free (blocked h) b mem
    rw [redirected_blocked h]
    by_cases eq : b.src = a.dst.embed
    · simp [eq, (embed_ne_scratch a.dst .saved).symm]
    · simp [eq, free]

theorem remaining_written (v : ValidPending (a :: rest)) {b : PendingAssignment cls}
    (hb : b ∈ rest) :
    pendingEffect (remaining a rest) b.dst = redirected a b.src := by
  have nd := (remaining_valid v).unique
  rw [remaining_eq] at nd ⊢
  exact pendingEffect_written nd (List.mem_map_of_mem hb)

theorem one_step
    (perm : ps.Perm (a :: rest)) (valid : ValidPending ps)
    (blocked : a.ready = false → ∀ b ∈ a :: rest, b.ready = false)
    (dst : ProgramLocation cls) :
    pendingEffect ps dst =
      origin ((emitted a).map copyPhase) (pendingEffect (remaining a rest) dst) := by
  have v := valid.perm perm
  have head : a ∈ a :: rest := by simp
  by_cases chosen : dst = a.dst
  · subst dst
    have gone : a.dst ∉ (remaining a rest).map PendingAssignment.dst := by
      rw [remaining_dsts]
      exact (List.nodup_cons.mp v.unique).1
    rw [pendingEffect_written valid.unique (perm.mem_iff.mpr head), pendingEffect_absent gone]
    exact (selected_origin fun h => v.saved_free (blocked h) a head).symm
  by_cases survives : dst ∈ rest.map PendingAssignment.dst
  · obtain ⟨b, hb, rfl⟩ := List.mem_map.mp survives
    have mem := perm.mem_iff.mpr (List.mem_cons_of_mem a hb)
    rw [pendingEffect_written valid.unique mem, remaining_written v hb]
    exact (survivor_origin v blocked hb).symm
  · have unwritten : dst ∉ ps.map PendingAssignment.dst := by
      rw [(perm.map _).mem_iff, List.map_cons, List.mem_cons]
      exact fun h => h.elim chosen survives
    have absent : dst ∉ (remaining a rest).map PendingAssignment.dst := by
      rw [remaining_dsts]; exact survives
    rw [pendingEffect_absent unwritten, pendingEffect_absent absent,
        emitted_origin a _ (embed_ne_scratch _ _)]
    simp [chosen]

end Resolver

/-- The step's sequential copies followed by the residual parallel phase
    have the same program origins as the initial parallel phase. -/
theorem step_correct (h : ps ≠ []) (valid : ValidPending ps) (dst : ProgramLocation cls) :
    let r := step ps h
    pendingEffect ps dst =
      origin (r.copies.map copyPhase ++ [pendingPhase r.remaining]) dst.embed := by
  simp only [origin, List.foldr_append, List.foldr_cons, List.foldr_nil]
  apply Resolver.one_step (selected_perm ps (select ps h)) valid _ dst
  intro blocked b hb
  exact select_blocked h blocked b ((selected_perm ps (select ps h)).mem_iff.mpr hb)

end CloverJIT
