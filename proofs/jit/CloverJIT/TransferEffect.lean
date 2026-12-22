import CloverJIT.Transfer

namespace CloverJIT

structure TraceAssignment (T : Target) where
  ty : T.AllocationType
  dst : AnyStorage T
  src : AnyStorage T

structure TracePhase (T : Target) where
  assignments : List (TraceAssignment T)
  unique : (assignments.map (·.dst)).Nodup

abbrev Trace (T : Target) := List (TracePhase T)

variable {T : Target}

def ofPhase (p : ParallelTransfer T) : TracePhase T where
  assignments := p.assignments.map fun a =>
    ⟨a.ty, .program a.dst.storage, .program a.src.storage⟩
  unique := by
    have lifted : ((p.assignments.map (·.dst.storage)).map (AnyStorage.program (T := T))).Nodup :=
      p.unique.map (AnyStorage.program (T := T)) (fun _ _ ne eq => ne (AnyStorage.program.inj eq))
    simpa [List.map_map, Function.comp_def] using lifted

def ofSchedule (s : Sequence T) : Trace T := s.map ofPhase

/-- Each sequential copy forms its own phase, including writes to scratch. -/
def ofCopy (scratch : Scratch T) (c : InsertedCopy T) : TracePhase T :=
  let a : TraceAssignment T := match c with
    | @InsertedCopy.mov _ ty dst src => ⟨ty, dst.storage scratch, src.storage scratch⟩
    | @InsertedCopy.loadStack _ ty dst src => ⟨ty, dst.storage scratch, .program (T.stackStorage src)⟩
    | @InsertedCopy.storeStack _ ty dst src => ⟨ty, .program (T.stackStorage dst), src.storage scratch⟩
  ⟨[a], by simp⟩

def ofCopies (scratch : Scratch T) (cs : Copies T) : Trace T :=
  cs.map (ofCopy scratch)

/-- Follow at most one assignment per phase. -/
def lookup (phase : TracePhase T) (loc : AnyStorage T) : AnyStorage T :=
  match phase.assignments.find? (fun a => decide (a.dst = loc)) with
  | some a => a.src
  | none => loc

def origin (t : Trace T) (dst : AnyStorage T) : AnyStorage T :=
  t.foldr lookup dst

/-- A member is the unique writer of its destination in this phase. -/
theorem TracePhase.lookup_of_mem (p : TracePhase T) {a : TraceAssignment T}
    (h : a ∈ p.assignments) : lookup p a.dst = a.src := by
  rcases p with ⟨as, unique⟩
  change a ∈ as at h
  unfold lookup
  induction as with
  | nil => contradiction
  | cons b as ih =>
    obtain ⟨fresh, rest⟩ := List.nodup_cons.mp unique
    rcases List.mem_cons.mp h with rfl | mem
    · simp
    · have ne : b.dst ≠ a.dst := fun eq => fresh (List.mem_map.mpr ⟨a, mem, eq.symm⟩)
      simp [ne]
      exact ih rest mem

/-- A location may be read any number of times without changing its origin. -/
theorem origin_of_not_written (t : Trace T) (loc : AnyStorage T)
    (miss : ∀ p ∈ t, ∀ a ∈ p.assignments, a.dst ≠ loc) :
    origin t loc = loc := by
  induction t with
  | nil => rfl
  | cons p rest ih =>
    change lookup p (origin rest loc) = loc
    rw [ih (fun q hq => miss q (List.mem_cons_of_mem _ hq))]
    have absent : p.assignments.find? (fun a => decide (a.dst = loc)) = none := by
      simp only [List.find?_eq_none, decide_eq_true_eq]
      exact miss p List.mem_cons_self
    simp [lookup, absent]

/-- Ignore final scratch contents, but retain incoming scratch origins. -/
abbrev TransferEffect (T : Target) := T.ProgramStorage → AnyStorage T

def effect (t : Trace T) : TransferEffect T :=
  fun dst => origin t (.program dst)

def scheduledEffect (s : Sequence T) := effect (ofSchedule s)

def copyEffect (scratch : Scratch T) (cs : Copies T) := effect (ofCopies scratch cs)

variable {V : Type}

/-- Every assignment reads the same incoming snapshot. -/
def executePhase (before : AnyStorage T → V) (p : TracePhase T) : AnyStorage T → V :=
  p.assignments.foldl (fun after a loc =>
    if loc = a.dst then before a.src else after loc) before

def execute (before : AnyStorage T → V) (t : Trace T) : AnyStorage T → V :=
  t.foldl executePhase before

-- The prefix has already updated `after`. A miss keeps that result, while
-- the unique writer on a hit still reads the original `before`.
private theorem executeAssignments (before after : AnyStorage T → V)
    (as : List (TraceAssignment T)) (unique : (as.map (·.dst)).Nodup) (loc : AnyStorage T) :
    as.foldl (fun state a x => if x = a.dst then before a.src else state x) after loc =
      match as.find? (fun a => decide (a.dst = loc)) with
      | some a => before a.src
      | none => after loc := by
  induction as generalizing after with
  | nil => rfl
  | cons a as ih =>
    obtain ⟨fresh, rest⟩ := List.nodup_cons.mp unique
    rw [List.foldl_cons, ih _ rest]
    by_cases hit : a.dst = loc
    · subst loc
      have miss : as.find? (fun b => decide (b.dst = a.dst)) = none := by
        simp [List.mem_map] at fresh ⊢
        exact fresh
      simp [miss]
    · simp [hit, Ne.symm hit]

theorem executePhase_eq_lookup (before : AnyStorage T → V) (p : TracePhase T)
    (loc : AnyStorage T) :
    executePhase before p loc = before (lookup p loc) := by
  unfold executePhase lookup
  rw [executeAssignments before before p.assignments p.unique]
  split <;> rfl

theorem execute_eq_origin (before : AnyStorage T → V) (t : Trace T) (dst : AnyStorage T) :
    execute before t dst = before (origin t dst) := by
  induction t generalizing before with
  | nil => rfl
  | cons p t ih =>
    exact (ih (executePhase before p)).trans (executePhase_eq_lookup before p (origin t dst))

end CloverJIT
