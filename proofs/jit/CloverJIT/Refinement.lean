import CloverJIT.TransferEffect

namespace CloverJIT

/-- An untyped cell cannot be read until a write supplies a value. -/
abbrev Typing (T : Target) := T.AnyStorage → Option T.AllocationType

variable {T : Target}

def PhaseReads (σ : Typing T) (p : TracePhase T) : Prop :=
  ∀ a ∈ p.assignments, σ a.src = some a.ty

def TraceReads (σ : Typing T) : Trace T → Prop
  | [] => True
  | p :: rest => PhaseReads σ p ∧ TraceReads (executePhase σ p) rest

def TypeConsistentTrace (t : Trace T) : Prop :=
  ∃ σ, TraceReads σ t

def TypeConsistent (s : Sequence T) : Prop :=
  TypeConsistentTrace (ofSchedule s)

/-- Equal program origins and legal reads for every admissible input typing.
    Require a witness so that an inconsistent input cannot refine vacuously. -/
def Refines (input output : Trace T) : Prop :=
  effect input = effect output ∧
  TypeConsistentTrace input ∧
  ∀ σ, TraceReads σ input → TraceReads σ output

theorem TraceReads.append_iff (σ : Typing T) (a b : Trace T) :
    TraceReads σ (a ++ b) ↔ TraceReads σ a ∧ TraceReads (execute σ a) b := by
  induction a generalizing σ with
  | nil => simp [TraceReads, execute]
  | cons p a ih =>
    simp only [List.cons_append, TraceReads, ih, and_assoc]
    rfl

theorem origin_append (a b : Trace T) (loc : T.AnyStorage) :
    origin (a ++ b) loc = origin a (origin b loc) :=
  List.foldr_append

namespace Refines

variable {a b c : Trace T}

theorem consistent (h : Refines a b) : TypeConsistentTrace b := by
  obtain ⟨σ, reads⟩ := h.2.1
  exact ⟨σ, h.2.2 σ reads⟩

theorem values (h : Refines a b) {V : Type} (before : T.AnyStorage → V)
    (dst : T.ProgramStorage) :
    execute before a (T.embed dst) = execute before b (T.embed dst) := by
  rw [execute_eq_origin, execute_eq_origin]
  exact congrArg before (congrFun h.1 dst)

theorem types (h : Refines a b) (σ : Typing T) (reads : TraceReads σ a) :
    TraceReads σ b ∧ ∀ p : T.ProgramStorage, execute σ a (T.embed p) = execute σ b (T.embed p) :=
  ⟨h.2.2 σ reads, h.values σ⟩

theorem trans (h : Refines a b) (next : Refines b c) : Refines a c :=
  ⟨h.1.trans next.1, h.2.1, fun σ reads => next.2.2 σ (h.2.2 σ reads)⟩

/-- The common prefix can supply a live scratch value to either suffix. -/
theorem prepend (h : Refines a b) (pre : Trace T)
    (valid : TypeConsistentTrace (pre ++ a)) :
    Refines (pre ++ a) (pre ++ b) := by
  refine ⟨?_, valid, ?_⟩
  · funext dst
    unfold effect
    rw [origin_append, origin_append]
    exact congrArg (origin pre) (congrFun h.1 dst)
  · intro σ reads
    rw [TraceReads.append_iff] at reads ⊢
    exact ⟨reads.1, h.2.2 _ reads.2⟩

theorem «continue» {pre : Trace T} (step : Refines a (pre ++ b))
    (rest : Refines b c) : Refines a (pre ++ c) :=
  step.trans (rest.prepend pre step.consistent)

end Refines
end CloverJIT
