import CloverJIT.Resolver

namespace CloverJIT

variable {cls : RegisterClass} {ps : List (PendingAssignment cls)}

namespace Resolver

variable {a : PendingAssignment cls} {rest : List (PendingAssignment cls)}

theorem remaining_valid (v : ValidPending (a :: rest)) : ValidPending (remaining a rest) := by
  constructor
  · rw [remaining_dsts]
    exact (List.nodup_cons.mp v.unique).2
  · rw [remaining_eq]
    simp only [List.forall_mem_map]
    intro b hb
    rcases redirected_cases a b.src with eq | ⟨_, eq⟩ | ⟨_, eq⟩
    · rw [eq]; exact v.noIdentity b (List.mem_cons_of_mem _ hb)
    · rw [eq]; exact surviving_dst v hb
    · rw [eq]; exact (embed_ne_scratch _ _).symm
  · rw [remaining_eq]
    simp only [List.forall_mem_map]
    intro b hb
    exact redirected_noTemporary a (v.noTemporary b (List.mem_cons_of_mem _ hb))
  · rw [remaining_eq]
    simp only [List.forall_mem_map, Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq,
      Bool.not_eq_true', List.any_eq_false, survivors_eq]
    intro b hb
    rw [v.readiness b (List.mem_cons_of_mem _ hb)]
    by_cases same : a.src = b.dst.embed
    · simp [same]
    · rw [readers_unchanged v hb same]
      simp [Ne.symm same]

end Resolver

theorem step_preserves_valid (h : ps ≠ []) (valid : ValidPending ps) :
    ValidPending (step ps h).remaining :=
  Resolver.remaining_valid (valid.perm (selected_perm ps (select ps h)))

end CloverJIT
