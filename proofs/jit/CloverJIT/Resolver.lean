import CloverJIT.Composition

namespace CloverJIT

variable {cls : RegisterClass}

structure PendingAssignment (cls : RegisterClass) where
  dst   : ProgramLocation cls
  src   : AnyLocation cls
  ready : Bool
  deriving DecidableEq, Repr

inductive Substitution (cls : RegisterClass) where
  | save (src : ProgramLocation cls)
  | reuseLoad (slot : StackSlot cls) (dst : ProgramRegister cls)
  deriving DecidableEq, Repr

def Substitution.apply (sub : Substitution cls) (src : AnyLocation cls) : AnyLocation cls :=
  match sub with
  | .save old =>
      if src = old.embed then .reg (.inr .saved) else src
  | .reuseLoad slot dst =>
      if src = .stack slot then .reg (.inl dst) else src

def initializePending (transfer : NormalizedTransfer cls) : List (PendingAssignment cls) :=
  let assignments := transfer.val.assignments
  assignments.map fun a =>
    ⟨a.dst, a.src.embed, !assignments.any (fun b => b.src == a.dst)⟩

/-- Prefer register destinations, then stores, then stack-to-stack copies.
    Blocked assignments tie for last so the first breaks a cycle when necessary. -/
def PendingAssignment.priority (a : PendingAssignment cls) : Nat :=
  if a.ready then
    match a.dst, a.src with
    | .reg _, _ => 1
    | .stack _, .reg _ => 2
    | .stack _, .stack _ => 3
  else 4

-- Carry the winning priority back with the index to avoid repeated list lookups.
private def best (a : PendingAssignment cls) (rest : List (PendingAssignment cls)) :
    Fin (rest.length + 1) × Nat :=
  match rest with
  | [] => (0, a.priority)
  | b :: tail =>
    let (i, priority) := best b tail
    if a.priority ≤ priority then (0, a.priority) else (i.succ, priority)

def select (ps : List (PendingAssignment cls)) (h : ps ≠ []) : Fin ps.length :=
  match ps with
  | [] => False.elim (h rfl)
  | a :: rest => (best a rest).1

def PendingAssignment.emit (a : PendingAssignment cls) : List (InsertedCopy cls) :=
  match a.dst, a.src with
  | .reg dst, .reg src => [.mov (.inl dst) src]
  | .reg dst, .stack slot => [.loadStack (.inl dst) slot]
  | .stack dst, .reg src => [.storeStack dst src]
  | .stack dst, .stack src =>
    [.loadStack (.inr .temporary) src, .storeStack dst (.inr .temporary)]

def saveDestination (dst : ProgramLocation cls) : InsertedCopy cls :=
  match dst with
  | .reg r => .mov (.inr .saved) (.inl r)
  | .stack slot => .loadStack (.inr .saved) slot

def PendingAssignment.substitution (a : PendingAssignment cls) : Option (Substitution cls) :=
  if a.ready then
    match a.dst, a.src with
    | .reg dst, .stack slot => some (.reuseLoad slot dst)
    | _, _ => none
  else some (.save a.dst)

def redirect (ps : List (PendingAssignment cls)) (sub : Option (Substitution cls)) :
    List (PendingAssignment cls) :=
  match sub with
  | none => ps
  | some r => ps.map fun a => { a with src := r.apply a.src }

/-- After redirection only the writer of the consumed source can become ready. -/
def updateReady (ps : List (PendingAssignment cls)) (src : AnyLocation cls) :
    List (PendingAssignment cls) :=
  if ps.any (fun a => a.src == src) then ps
  else ps.map fun a => { a with ready := a.ready || a.dst.embed == src }

structure StepResult (cls : RegisterClass) where
  copies    : List (InsertedCopy cls)
  remaining : List (PendingAssignment cls)

def step (ps : List (PendingAssignment cls)) (h : ps ≠ []) : StepResult cls :=
  let i := select ps h
  let a := ps.get i
  let copies := if a.ready then a.emit else saveDestination a.dst :: a.emit
  let survivors := redirect (ps.eraseIdx i.val) a.substitution
  ⟨copies, updateReady survivors a.src⟩

theorem step_length (ps : List (PendingAssignment cls)) (h : ps ≠ []) :
    (step ps h).remaining.length = ps.length - 1 := by
  have update_length (xs : List (PendingAssignment cls)) (src : AnyLocation cls) :
      (updateReady xs src).length = xs.length := by
    unfold updateReady
    split <;> simp
  have redirect_length (xs : List (PendingAssignment cls)) (sub : Option (Substitution cls)) :
      (redirect xs sub).length = xs.length := by
    cases sub <;> simp [redirect]
  simp only [step, update_length, redirect_length, List.length_eraseIdx_of_lt (select ps h).isLt]

def resolvePending (ps : List (PendingAssignment cls)) : List (InsertedCopy cls) :=
  if h : ps = [] then []
  else
    let r := step ps h
    r.copies ++ resolvePending r.remaining
termination_by ps.length
decreasing_by
  rw [step_length]
  exact Nat.sub_lt (List.length_pos_iff.mpr h) Nat.zero_lt_one

def resolve (transfer : NormalizedTransfer cls) : List (InsertedCopy cls) :=
  resolvePending (initializePending transfer)

def lowerSequence (phases : TransferSequence cls) : List (InsertedCopy cls) :=
  resolve (compose phases)

end CloverJIT
