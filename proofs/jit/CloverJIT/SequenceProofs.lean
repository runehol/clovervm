import CloverJIT.ResolverProofs

namespace CloverJIT

variable {cls : RegisterClass}

/-- For every input sequence and every program destination, the emitted
    copies have exactly the scheduled origin. -/
theorem lowerSequence_correct (phases : TransferSequence cls) :
    scheduledEffect phases = copyEffect (lowerSequence phases) := by
  rw [lowerSequence, resolve_correct]
  funext dst
  exact congrArg ProgramLocation.embed (compose_correct phases dst).symm

/-- Count every read and write, even if its result is later overwritten. -/
def UsesLocation (copies : List (InsertedCopy cls)) (loc : AnyLocation cls) : Prop :=
  ∃ c ∈ copies, ∃ t ∈ copyPhase c, t.dst = loc ∨ t.src = loc

namespace Resolver

def pendingUses (ps : List (PendingAssignment cls)) (loc : ProgramLocation cls) : Prop :=
  ∃ a ∈ ps, a.dst = loc ∨ a.src = loc.embed

variable {loc : ProgramLocation cls} {a : PendingAssignment cls}
  {rest : List (PendingAssignment cls)}

private theorem emit_locations (used : UsesLocation a.emit loc.embed) :
    a.dst = loc ∨ a.src = loc.embed := by
  rcases a with ⟨dst, src, ready⟩
  cases dst <;> cases src <;> cases loc <;>
    simp [UsesLocation, PendingAssignment.emit, copyPhase, ProgramLocation.embed, or_comm] at used ⊢ <;>
    assumption

private theorem emitted_locations (used : UsesLocation (emitted a) loc.embed) :
    a.dst = loc ∨ a.src = loc.embed := by
  unfold emitted at used
  split at used
  · exact emit_locations used
  · obtain ⟨c, hc, ht⟩ := used
    rcases List.mem_cons.mp hc with rfl | hm
    · left
      cases hd : a.dst <;> cases loc <;>
        simp [hd, saveDestination, copyPhase, ProgramLocation.embed] at ht ⊢ <;> exact ht
    · exact emit_locations ⟨c, hm, ht⟩

/-- A surviving source is unchanged, names the completed destination, or
    is saved scratch. Only the first two can be program locations. -/
private theorem remaining_locations (used : pendingUses (remaining a rest) loc) :
    pendingUses (a :: rest) loc := by
  obtain ⟨b, hb, endpoint⟩ := used
  rw [remaining_eq] at hb
  obtain ⟨c, hc, rfl⟩ := List.mem_map.mp hb
  have mem := List.mem_cons_of_mem a hc
  rcases endpoint with dst | src
  · exact ⟨c, mem, Or.inl dst⟩
  · change redirected a c.src = loc.embed at src
    rcases redirected_cases a c.src with eq | ⟨_, eq⟩ | ⟨_, eq⟩
    · exact ⟨c, mem, Or.inr (eq.symm.trans src)⟩
    · exact ⟨a, List.mem_cons_self, Or.inl (embed_inj.mp (eq.symm.trans src))⟩
    · exact False.elim (embed_ne_scratch loc .saved (src.symm.trans eq))

theorem resolvePending_locations (ps : List (PendingAssignment cls))
    (used : UsesLocation (resolvePending ps) loc.embed) : pendingUses ps loc := by
  induction ps using resolvePending.induct with
  | case1 => simp [resolvePending.eq_1, UsesLocation] at used
  | case2 ps h r ih =>
    let i := select ps h
    have perm := selected_perm ps i
    have fromStep : pendingUses (ps.get i :: ps.eraseIdx i.val) loc := by
      rw [resolvePending.eq_1, dite_eq_right h] at used
      obtain ⟨c, hc, ht⟩ := used
      rcases List.mem_append.mp hc with head | tail
      · exact ⟨ps.get i, List.mem_cons_self, emitted_locations ⟨c, head, ht⟩⟩
      · exact remaining_locations (ih ⟨c, tail, ht⟩)
    obtain ⟨b, hb, endpoint⟩ := fromStep
    exact ⟨b, perm.mem_iff.mpr hb, endpoint⟩

end Resolver

/-- Lowering introduces no program register or stack slot, even in dead copies. -/
theorem lowerSequence_locations (phases : TransferSequence cls) (loc : ProgramLocation cls)
    (used : UsesLocation (lowerSequence phases) loc.embed) : MentionsLocation phases loc := by
  obtain ⟨a, ha, endpoint⟩ :=
    Resolver.resolvePending_locations (initializePending (compose phases)) used
  obtain ⟨t, ht, rfl⟩ := List.mem_map.mp ha
  obtain ⟨dst, src⟩ := compose_locations phases t ht
  change t.dst = loc ∨ t.src.embed = loc.embed at endpoint
  rw [embed_inj] at endpoint
  rcases endpoint with rfl | rfl
  · exact dst
  · exact src

end CloverJIT
