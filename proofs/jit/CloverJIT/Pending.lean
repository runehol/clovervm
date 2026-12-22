import CloverJIT.Composition
import CloverJIT.Refinement

namespace CloverJIT

/-- A save may survive between steps. A temporary never does. -/
inductive PendingSource (T : Target) (ty : T.AllocationType) where
  | program (loc : ProgramLocation T ty)
  | saved

structure PendingAssignment (T : Target) where
  ty    : T.AllocationType
  dst   : ProgramLocation T ty
  src   : PendingSource T ty
  ready : Bool

variable {T : Target} {ty : T.AllocationType} {ps : List (PendingAssignment T)}

def PendingSource.storage (scratch : Scratch T) : PendingSource T ty → AnyStorage T
  | .program loc => .program loc.storage
  | .saved => .scratch (scratch.saved ty)

def initializePending (transfer : NormalizedTransfer T) : List (PendingAssignment T) :=
  let assignments := transfer.val.assignments
  assignments.map fun a =>
    ⟨a.ty, a.dst, .program a.src, !assignments.any (fun b => decide (b.src.storage = a.dst.storage))⟩

/-- Prefer register destinations, then stores, then stack-to-stack copies.
    A saved source already occupies a register. Blocked assignments tie for last. -/
def PendingAssignment.priority (a : PendingAssignment T) : Nat :=
  if a.ready then
    match a.dst, a.src with
    | .reg _, _ => 1
    | .stack _, .program (.stack _) => 3
    | .stack _, _ => 2
  else 4

-- Carry the winning priority back with the index to avoid repeated list lookups.
private def best (a : PendingAssignment T) (rest : List (PendingAssignment T)) :
    Fin (rest.length + 1) × Nat :=
  match rest with
  | [] => (0, a.priority)
  | b :: tail =>
    let (i, priority) := best b tail
    if a.priority ≤ priority then (0, a.priority) else (i.succ, priority)

def select (ps : List (PendingAssignment T)) (h : ps ≠ []) : Fin ps.length :=
  match ps with
  | [] => False.elim (h rfl)
  | a :: rest => (best a rest).1

private theorem best_spec (a : PendingAssignment T) (rest : List (PendingAssignment T)) :
    ((a :: rest).get (best a rest).1).priority = (best a rest).2 ∧
    ∀ i : Fin (rest.length + 1), (best a rest).2 ≤ ((a :: rest).get i).priority ∧
      (i < (best a rest).1 → (best a rest).2 < ((a :: rest).get i).priority) := by
  induction rest generalizing a with
  | nil => simp [best]
  | cons b tail ih =>
    obtain ⟨eq, bound⟩ := ih b
    rw [best]
    generalize best b tail = winner at *
    obtain ⟨i, priority⟩ := winner
    dsimp only at *
    split
    next le =>
      refine ⟨rfl, ?_⟩
      intro j
      refine ⟨?_, fun h => False.elim (Nat.not_lt_zero j.val h)⟩
      cases j using Fin.cases with
      | zero => exact Nat.le_refl _
      | succ k => exact Nat.le_trans le (bound k).1
    next gt =>
      refine ⟨?_, ?_⟩
      · simpa [Fin.succ] using eq
      intro j
      cases j using Fin.cases with
      | zero => exact ⟨Nat.le_of_not_ge gt, fun _ => Nat.lt_of_not_ge gt⟩
      | succ k => exact ⟨(bound k).1, fun h => (bound k).2 (Fin.succ_lt_succ_iff.mp h)⟩

theorem select_spec (h : ps ≠ []) (i : Fin ps.length) :
    (ps.get (select ps h)).priority ≤ (ps.get i).priority ∧
    (i < select ps h → (ps.get (select ps h)).priority < (ps.get i).priority) := by
  cases ps with
  | nil => contradiction
  | cons a rest =>
    unfold select
    obtain ⟨eq, bound⟩ := best_spec a rest
    rw [eq]
    exact bound i

/-- A blocked selection means the whole pending list is blocked. -/
theorem select_blocked (h : ps ≠ []) (blocked : (ps.get (select ps h)).ready = false) :
    ∀ a ∈ ps, a.ready = false := by
  intro a mem
  obtain ⟨i, eq⟩ := List.get_of_mem mem
  have le := (select_spec h i).1
  rw [eq] at le
  simp only [PendingAssignment.priority, blocked, Bool.false_eq_true, ↓reduceIte] at le
  cases r : a.ready
  · rfl
  · simp only [r, ↓reduceIte] at le
    split at le <;> contradiction

variable {scratch : Scratch T} {σ : Typing T}

def Readable (scratch : Scratch T) (σ : Typing T) (ps : List (PendingAssignment T)) : Prop :=
  ∀ a ∈ ps, σ (a.src.storage scratch) = some a.ty

def ReadersAgree (scratch : Scratch T) (ps : List (PendingAssignment T)) : Prop :=
  ∀ a ∈ ps, ∀ b ∈ ps, a.src.storage scratch = b.src.storage scratch → a.ty = b.ty

theorem Readable.readersAgree (h : Readable scratch σ ps) : ReadersAgree scratch ps := by
  intro a ha b hb same
  exact Option.some.inj ((h a ha).symm.trans ((congrArg σ same).trans (h b hb)))

structure ValidPending (scratch : Scratch T) (ps : List (PendingAssignment T)) : Prop where
  unique : (ps.map (·.dst.storage)).Nodup
  noIdentity : ∀ a ∈ ps, a.src.storage scratch ≠ .program a.dst.storage
  readiness : ∀ a ∈ ps, a.ready = true ↔
    ∀ b ∈ ps, b.src.storage scratch ≠ .program a.dst.storage
  readable : ∃ σ, Readable scratch σ ps

theorem initializePending_readable (scratch : Scratch T) (n : NormalizedTransfer T) :
    Readable scratch σ (initializePending n) ↔ TraceReads σ (ofSchedule [n.val]) := by
  simp [Readable, initializePending, PendingSource.storage, ofSchedule, TraceReads,
    PhaseReads, ofPhase]

theorem initializePending_valid (scratch : Scratch T) (n : NormalizedTransfer T)
    (consistent : TypeConsistent [n.val]) : ValidPending scratch (initializePending n) := by
  constructor
  · simpa [initializePending, Function.comp_def] using n.val.unique
  · simp only [initializePending, List.forall_mem_map, PendingSource.storage,
      ne_eq, AnyStorage.program.injEq]
    exact fun a ha => Ne.symm (n.property a ha)
  · simp [initializePending, PendingSource.storage, List.any_eq_false]
  · obtain ⟨σ, reads⟩ := consistent
    exact ⟨σ, (initializePending_readable scratch n).mpr reads⟩

end CloverJIT
