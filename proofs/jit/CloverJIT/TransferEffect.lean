import CloverJIT.Transfer

namespace CloverJIT

structure TraceAssignment (T : Target) where
  ty : T.AllocationType
  dst : T.AnyStorage
  src : T.AnyStorage

structure TracePhase (T : Target) where
  assignments : List (TraceAssignment T)
  unique : (assignments.map (·.dst)).Nodup

abbrev Trace (T : Target) := List (TracePhase T)

variable {T : Target}

def ofPhase (p : ParallelTransfer T) : TracePhase T where
  assignments := p.assignments.map fun a =>
    ⟨a.ty, T.embed a.dst.storage, T.embed a.src.storage⟩
  unique := by
    have lifted : ((p.assignments.map (·.dst.storage)).map T.embed).Nodup :=
      p.unique.map T.embed (fun _ _ ne eq => ne (T.embed_injective eq))
    simpa [List.map_map, Function.comp_def] using lifted

def ofSchedule (s : Sequence T) : Trace T := s.map ofPhase

/-- Each sequential copy forms its own phase, including writes to scratch. -/
def ofCopy (scratch : Scratch T) (c : InsertedCopy T) : TracePhase T :=
  let a : TraceAssignment T := match c with
    | @InsertedCopy.mov _ ty dst src => ⟨ty, dst.storage scratch, src.storage scratch⟩
    | @InsertedCopy.loadStack _ ty dst src => ⟨ty, dst.storage scratch, T.embed (T.stackStorage src)⟩
    | @InsertedCopy.storeStack _ ty dst src => ⟨ty, T.embed (T.stackStorage dst), src.storage scratch⟩
  ⟨[a], by simp⟩

def ofCopies (scratch : Scratch T) (cs : Copies T) : Trace T :=
  cs.map (ofCopy scratch)

/-- Follow at most one assignment per phase. -/
def lookup (phase : TracePhase T) (loc : T.AnyStorage) : T.AnyStorage :=
  match phase.assignments.find? (fun a => decide (a.dst = loc)) with
  | some a => a.src
  | none => loc

def origin (t : Trace T) (dst : T.AnyStorage) : T.AnyStorage :=
  t.foldr lookup dst

/-- Ignore final scratch contents, but retain incoming scratch origins. -/
abbrev TransferEffect (T : Target) := T.ProgramStorage → T.AnyStorage

def effect (t : Trace T) : TransferEffect T :=
  fun dst => origin t (T.embed dst)

def scheduledEffect (s : Sequence T) := effect (ofSchedule s)

def copyEffect (scratch : Scratch T) (cs : Copies T) := effect (ofCopies scratch cs)

variable {V : Type}

/-- Every assignment reads the same incoming snapshot. -/
def executePhase (before : T.AnyStorage → V) (p : TracePhase T) : T.AnyStorage → V :=
  p.assignments.foldl (fun after a loc =>
    if loc = a.dst then before a.src else after loc) before

def execute (before : T.AnyStorage → V) (t : Trace T) : T.AnyStorage → V :=
  t.foldl executePhase before

-- The prefix has already updated `after`. A miss keeps that result, while
-- the unique writer on a hit still reads the original `before`.
private theorem executeAssignments (before after : T.AnyStorage → V)
    (as : List (TraceAssignment T)) (unique : (as.map (·.dst)).Nodup) (loc : T.AnyStorage) :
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

theorem executePhase_eq_lookup (before : T.AnyStorage → V) (p : TracePhase T)
    (loc : T.AnyStorage) :
    executePhase before p loc = before (lookup p loc) := by
  unfold executePhase lookup
  rw [executeAssignments before before p.assignments p.unique]
  split <;> rfl

theorem execute_eq_origin (before : T.AnyStorage → V) (t : Trace T) (dst : T.AnyStorage) :
    execute before t dst = before (origin t dst) := by
  induction t generalizing before with
  | nil => rfl
  | cons p t ih =>
    exact (ih (executePhase before p)).trans (executePhase_eq_lookup before p (origin t dst))

end CloverJIT
