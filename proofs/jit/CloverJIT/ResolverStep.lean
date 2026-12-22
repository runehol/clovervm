import CloverJIT.Cycle

namespace CloverJIT

variable {T : Target} {scratch : Scratch T} {ps : List (PendingAssignment T)}

/-- Project pending work as one parallel phase. Saved sources remain visible. -/
def ofPending (scratch : Scratch T) (ps : List (PendingAssignment T))
    (unique : (ps.map (·.dst.storage)).Nodup) : TracePhase T where
  assignments := ps.map fun a => ⟨a.ty, .program a.dst.storage, a.src.storage scratch⟩
  unique := by
    simpa [List.Nodup, List.pairwise_map, Function.comp_def] using unique

theorem ofPending_reads {σ : Typing T} (unique : (ps.map (·.dst.storage)).Nodup) :
    PhaseReads σ (ofPending scratch ps unique) ↔ Readable scratch σ ps := by
  simp [PhaseReads, ofPending, Readable]

theorem ofPending_initialize (scratch : Scratch T) (n : NormalizedTransfer T)
    (unique : ((initializePending n).map (·.dst.storage)).Nodup) :
    ofPending scratch (initializePending n) unique = ofPhase n.val := by
  simp [ofPending, initializePending, ofPhase, Function.comp_def, PendingSource.storage]

def PendingAssignment.emit (a : PendingAssignment T) : Copies T :=
  match a.dst, a.src with
  | .reg dst, .program (.reg src) => [.mov (.program dst) (.program src)]
  | .reg dst, .saved => [.mov (.program dst) .saved]
  | .reg dst, .program (.stack slot) => [.loadStack (.program dst) slot]
  | .stack dst, .program (.reg src) => [.storeStack dst (.program src)]
  | .stack dst, .saved => [.storeStack dst .saved]
  | .stack dst, .program (.stack src) =>
    [.loadStack .temporary src, .storeStack dst .temporary]

def PendingAssignment.readySubstitution (a : PendingAssignment T) : Option (Substitution T a.ty) :=
  match a.dst, a.src with
  | .reg dst, .program (.stack slot) => some (.reuseLoad slot dst)
  | _, _ => none

structure StepResult (T : Target) where
  copies : Copies T
  remaining : List (PendingAssignment T)

def emitReady (a : PendingAssignment T) (rest : List (PendingAssignment T)) : StepResult T :=
  ⟨a.emit, remaining a rest a.readySubstitution⟩

def breakCycle (a : PendingAssignment T) (rest : List (PendingAssignment T))
    (src : CycleSource T) : StepResult T :=
  ⟨src.save :: a.emit, remaining a rest (some src.substitution)⟩

def step (ps : List (PendingAssignment T)) (h : ps ≠ []) : StepResult T :=
  let i := select ps h
  let a := ps.get i
  let rest := ps.eraseIdx i.val
  if a.ready then emitReady a rest
  else
    match findReader rest a.dst.storage with
    | some src => breakCycle a rest src
    | none => emitReady a rest  -- Unreachable for valid pending lists.

theorem step_dsts (ps : List (PendingAssignment T)) (h : ps ≠ []) :
    (step ps h).remaining.map (·.dst.storage) =
      (ps.eraseIdx (select ps h).val).map (·.dst.storage) := by
  unfold step
  dsimp only
  split
  · exact remaining_dsts _ _ _
  · split <;> exact remaining_dsts _ _ _

theorem step_length (ps : List (PendingAssignment T)) (h : ps ≠ []) :
    (step ps h).remaining.length = ps.length - 1 := by
  simpa [List.length_eraseIdx_of_lt (select ps h).isLt] using
    congrArg List.length (step_dsts ps h)

theorem step_unique (h : ps ≠ []) (unique : (ps.map (·.dst.storage)).Nodup) :
    ((step ps h).remaining.map (·.dst.storage)).Nodup := by
  rw [step_dsts]
  exact (List.nodup_cons.mp (((selected_perm ps (select ps h)).map _).nodup_iff.mp unique)).2

theorem ValidPending.selected_reader (valid : ValidPending scratch ps) (h : ps ≠ [])
    (blocked : (ps.get (select ps h)).ready = false) :
    ∃ src, findReader (ps.eraseIdx (select ps h).val) (ps.get (select ps h)).dst.storage =
      some src :=
  (valid.perm (selected_perm ps (select ps h))).findReader_some blocked

end CloverJIT
