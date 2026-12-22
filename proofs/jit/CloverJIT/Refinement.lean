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

def ScratchUntyped (σ : Typing T) : Prop :=
  ∀ loc, (∀ p : T.ProgramStorage, loc ≠ T.embed p) → σ loc = none

/-- The continuation can run without any incoming scratch contents. -/
def ScratchIndependent (c : Trace T) : Prop :=
  ∃ σ, ScratchUntyped σ ∧ TraceReads σ c

variable {a b c : Trace T}

/-- Agreement on cells typed by a witness suffices for every subsequent read. -/
private theorem reads_of_agree {ρ σ τ : Typing T} (witness : TraceReads ρ c)
    (reads : TraceReads σ c) (agree : ∀ loc, ρ loc ≠ none → σ loc = τ loc) :
    TraceReads τ c := by
  induction c generalizing ρ σ τ with
  | nil => trivial
  | cons p rest ih =>
    obtain ⟨first, later⟩ := witness
    obtain ⟨now, next⟩ := reads
    constructor
    · intro x hx
      rw [← agree x.src (by simp [first x hx])]
      exact now x hx
    · apply ih later next
      intro loc
      simp only [executePhase_eq_lookup]
      exact agree _

-- The embedding need not have a computable inverse. A disagreement
-- would put the cell outside program storage, where the witness is untyped.
private theorem ScratchUntyped.agree {ρ : Typing T} (empty : ScratchUntyped ρ)
    {V : Type} [DecidableEq V] {f g : T.AnyStorage → V}
    (same : ∀ p, f (T.embed p) = g (T.embed p)) (loc : T.AnyStorage)
    (typed : ρ loc ≠ none) : f loc = g loc := by
  apply Decidable.byContradiction
  intro ne
  apply typed
  exact empty loc fun p eq => ne (eq ▸ same p)

theorem ScratchIndependent.reads (h : ScratchIndependent c) {σ τ : Typing T}
    (reads : TraceReads σ c) (agree : ∀ p, σ (T.embed p) = τ (T.embed p)) :
    TraceReads τ c := by
  obtain ⟨_, empty, witness⟩ := h
  exact reads_of_agree witness reads (empty.agree agree)

/-- A changed origin must have supplied a legal read. -/
theorem TraceReads.origin_typed {σ : Typing T} (reads : TraceReads σ c)
    (loc : T.AnyStorage) (changed : origin c loc ≠ loc) : σ (origin c loc) ≠ none := by
  induction c generalizing σ with
  | nil => exact (changed rfl).elim
  | cons p rest ih =>
    obtain ⟨first, later⟩ := reads
    change lookup p (origin rest loc) ≠ loc at changed
    change σ (lookup p (origin rest loc)) ≠ none
    by_cases same : origin rest loc = loc
    · unfold lookup at changed ⊢
      split
      next x hit => simp [first x (List.mem_of_find?_eq_some hit)]
      next miss =>
        rw [miss] at changed
        exact (changed same).elim
    · rw [← executePhase_eq_lookup σ p]
      exact ih later same

theorem ScratchIndependent.origin_agree (h : ScratchIndependent c)
    {f g : T.AnyStorage → T.AnyStorage}
    (agree : ∀ p, f (T.embed p) = g (T.embed p)) (dst : T.ProgramStorage) :
    f (effect c dst) = g (effect c dst) := by
  obtain ⟨_, empty, witness⟩ := h
  by_cases same : effect c dst = T.embed dst
  · rw [same, agree]
  · exact empty.agree agree _ (witness.origin_typed _ same)

theorem Refines.append (h : Refines a b) (independent : ScratchIndependent c)
    (valid : TypeConsistentTrace (a ++ c)) : Refines (a ++ c) (b ++ c) := by
  refine ⟨?_, valid, ?_⟩
  · funext dst
    unfold effect
    rw [origin_append, origin_append]
    exact independent.origin_agree (f := origin a) (g := origin b) (congrFun h.1) dst
  · intro σ reads
    rw [TraceReads.append_iff] at reads ⊢
    obtain ⟨legal, agree⟩ := h.types σ reads.1
    exact ⟨legal, independent.reads reads.2 agree⟩

theorem Refines.scratchIndependent (h : Refines a b) (independent : ScratchIndependent a) :
    ScratchIndependent b := by
  obtain ⟨σ, empty, reads⟩ := independent
  exact ⟨σ, empty, h.2.2 σ reads⟩

-- Only source cells need their incoming types. A write to one of them
-- also gets its type from a source in the same set.
private theorem reads_of_sources {σ τ : Typing T} (reads : TraceReads σ c)
    (agree : ∀ p ∈ c, ∀ x ∈ p.assignments, σ x.src = τ x.src) : TraceReads τ c := by
  induction c generalizing σ τ with
  | nil => trivial
  | cons p rest ih =>
    obtain ⟨first, later⟩ := reads
    constructor
    · intro x hx
      rw [← agree p (by simp) x hx]
      exact first x hx
    · apply ih later
      intro q hq x hx
      rw [executePhase_eq_lookup, executePhase_eq_lookup]
      unfold lookup
      split
      next y hit => exact agree p (by simp) y (List.mem_of_find?_eq_some hit)
      next => exact agree q (by simp [hq]) x hx

theorem TypeConsistent.scratchIndependent {s : Sequence T} (valid : TypeConsistent s) :
    ScratchIndependent (ofSchedule s) := by
  obtain ⟨σ, reads⟩ := valid
  let sources := s.flatMap fun p => p.assignments.map fun a => T.embed a.src.storage
  refine ⟨fun loc => if loc ∈ sources then σ loc else none, ?_, ?_⟩
  · intro loc outside
    simp [sources, List.mem_flatMap, List.mem_map, Ne.symm (outside _)]
  · apply reads_of_sources reads
    intro p hp x hx
    obtain ⟨q, hq, rfl⟩ := List.mem_map.mp hp
    obtain ⟨y, hy, rfl⟩ := List.mem_map.mp hx
    exact (ite_eq_left (List.mem_flatMap.mpr ⟨q, hq, List.mem_map.mpr ⟨y, hy, rfl⟩⟩)).symm

end CloverJIT
