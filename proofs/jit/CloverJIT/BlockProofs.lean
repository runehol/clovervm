import CloverJIT.Block
import CloverJIT.SequenceProofs

namespace CloverJIT

variable {T : Target}

/-- The placement table, read directly from the allocated attachments without
    calling schedule or the transfer interpreter. -/
def AllocatedBlock.phasesAt (b : AllocatedBlock T) :
    Position → Option (Sequence T)
  | .body i => b.body[i]?.map fun inst =>
    (if i = 0 then b.entry else []) ++ inst.before
  | .beforeTerminator =>
    some ((if b.body.isEmpty then b.entry else []) ++ b.beforeTerminator)
  | .edge arm =>
    match b.terminator, arm with
    | .unconditionalBranch _ exit e, .unconditional => some (exit ++ e.moves)
    | .conditionalBranch _ exit t _, .trueEdge => some (exit ++ t.moves)
    | .conditionalBranch _ exit _ e, .falseEdge => some (exit ++ e.moves)
    | _, _ => none

/-- Exact ordered coverage, including repeated phases and absent positions. -/
theorem schedule_coverage (b : AllocatedBlock T) (pos : Position) :
    (schedule b).atPosition pos = b.phasesAt pos := by
  rcases b with ⟨entry, body, before, term⟩
  cases pos with
  | body i =>
    cases body <;> cases i <;>
      simp [schedule, Block.atPosition, AllocatedBlock.phasesAt]
  | beforeTerminator => cases body <;> rfl
  | edge arm => cases body <;> cases term <;> cases arm <;> rfl

/-- Check the complete sequence at each position, separately for each arm. -/
def ValidSchedule (interferes : Interference T) (b : AllocatedBlock T) : Prop :=
  ∀ pos phases, (schedule b).atPosition pos = some phases → ValidSequence interferes phases

theorem validSchedule_iff (interferes : Interference T) (b : AllocatedBlock T) :
    ValidSchedule interferes b ↔
      ∀ pos phases, b.phasesAt pos = some phases → ValidSequence interferes phases := by
  simp only [ValidSchedule, schedule_coverage]

variable {U V W : Type}

theorem Terminator.atArm_map (f : Arm → U → V) (term : Terminator U) (arm : Arm) :
    (term.map f).atArm arm = (term.atArm arm).map (f arm) := by
  cases term <;> cases arm <;> rfl

theorem Block.atPosition_map (f : U → V) (b : TransferBlock U) (pos : Position) :
    (Block.map f b).atPosition pos = (b.atPosition pos).map f := by
  cases pos with
  | body i => simp [Block.map, Block.atPosition, Function.comp_def]
  | beforeTerminator => rfl
  | edge arm => simp [Block.map, Block.atPosition, Terminator.atArm_map, Function.comp_def]

theorem Block.map_comp (f : U → V) (g : V → W) (b : TransferBlock U) :
    Block.map g (Block.map f b) = Block.map (g ∘ f) b := by
  rcases b with ⟨_, _, term⟩
  cases term <;> simp [Block.map, List.map_map, Function.comp_def, Terminator.map]

/-- Preserve the body in order, including repeated IDs. -/
theorem materialize_preserves_originals (b : AllocatedBlock T) :
    (materialize b).body.map Instruction.id = b.body.map Instruction.id := by
  simp only [materialize, Block.map, List.map_map, Function.comp_def]
  rcases b with ⟨_, body, _, _⟩
  cases body <;> rfl

def AllocatedTerminator.targets : AllocatedTerminator T → Terminator BlockId
  | .unconditionalBranch id _ e => .unconditionalBranch id e.target
  | .conditionalBranch id _ t e => .conditionalBranch id t.target e.target
  | .terminal id => .terminal id

theorem materialize_preserves_terminator (b : AllocatedBlock T) :
    (materialize b).terminator.map (fun _ e => e.target) = b.terminator.targets := by
  rcases b with ⟨_, body, _, term⟩
  cases body <;> cases term <;> rfl

/-- Erasure preserves the original instructions and routing. Every present
    position has its own trace, even when it contains no transfers. -/
def Block.Refines (a b : TransferBlock (Trace T)) : Prop :=
  Block.map (fun _ => ()) a = Block.map (fun _ => ()) b ∧
  ∀ pos, Option.Rel CloverJIT.Refines (a.atPosition pos) (b.atPosition pos)

variable {a b c : TransferBlock (Trace T)}

theorem Block.Refines.trans (h : Block.Refines a b) (next : Block.Refines b c) :
    Block.Refines a c := by
  refine ⟨h.1.trans next.1, fun pos => ?_⟩
  have ab := h.2 pos
  have bc := next.2 pos
  generalize a.atPosition pos = x, b.atPosition pos = y, c.atPosition pos = z at ab bc ⊢
  cases ab with
  | none => cases bc; exact .none
  | some left => cases bc with | some right => exact .some (left.trans right)

theorem materialize_sound {interferes : Interference T} {scratch : Scratch T}
    (safe : ScratchSafe interferes scratch) (refl : ∀ loc, interferes loc loc)
    (b : AllocatedBlock T) (h : ValidSchedule interferes b) :
    Block.Refines (Block.map ofSchedule (schedule b))
      (Block.map (ofCopies scratch) (materialize b)) := by
  unfold materialize
  constructor
  · simp only [Block.map_comp, Function.comp_def]
  · intro pos
    simp only [Block.atPosition_map]
    cases present : (schedule b).atPosition pos with
    | none => exact .none
    | some s => exact .some (lowerSequence_refines safe refl s (h pos s present).1)

def PreservesTypingAtPositions (a b : TransferBlock (Trace T)) : Prop :=
  ∀ pos, Option.Rel (fun t u => ∀ σ, TraceReads σ t →
    TraceReads σ u ∧ ∀ p, execute σ t (.program p) = execute σ u (.program p))
    (a.atPosition pos) (b.atPosition pos)

def UsesOnlyInputLocations (a b : TransferBlock (Trace T)) : Prop :=
  ∀ pos, Option.Rel (fun t u => ∀ p, Mentions u p → Mentions t p)
    (a.atPosition pos) (b.atPosition pos)

private theorem liftRefinement {P : Trace T → Trace T → Prop}
    (f : ∀ {t u}, Refines t u → P t u) {x y : Option (Trace T)}
    (r : Option.Rel Refines x y) : Option.Rel P x y := by
  cases r with
  | none => exact .none
  | some h => exact .some (f h)

theorem Block.Refines.types (h : Block.Refines a b) : PreservesTypingAtPositions a b :=
  fun pos => liftRefinement (fun r => r.types) (h.2 pos)

theorem Block.Refines.locations (h : Block.Refines a b) : UsesOnlyInputLocations a b :=
  fun pos => liftRefinement (fun r => r.locations) (h.2 pos)

/-- A block is determined by its erased structure and the data at every position. -/
private theorem block_eq {x y : TransferBlock U}
    (shape : Block.map (fun _ => ()) x = Block.map (fun _ => ()) y)
    (atPos : ∀ pos, x.atPosition pos = y.atPosition pos) : x = y := by
  rcases x with ⟨xs, before, term⟩
  rcases y with ⟨ys, before', term'⟩
  simp only [Block.map, Block.mk.injEq, true_and] at shape
  rw [Block.mk.injEq]
  refine ⟨?_, ?_, ?_⟩
  · apply List.ext_getElem?
    intro i
    have ids := congrArg (fun l => l[i]?) shape.1
    have moves := atPos (.body i)
    simp only [List.getElem?_map, Block.atPosition] at ids moves
    generalize xs[i]? = u, ys[i]? = v at ids moves ⊢
    rcases u with _ | ⟨_, _⟩ <;> rcases v with _ | ⟨_, _⟩ <;> simp_all
  · exact Option.some.inj (atPos .beforeTerminator)
  · have jump := atPos (.edge .unconditional)
    have yes := atPos (.edge .trueEdge)
    have no := atPos (.edge .falseEdge)
    have edge_eq (e f : Edge U) : e = f ↔ e.target = f.target ∧ e.moves = f.moves := by
      cases e; cases f; simp
    cases term <;> cases term' <;>
      simp_all [Terminator.map, Block.atPosition, Terminator.atArm]

theorem Block.Refines.effects (h : Block.Refines a b) :
    Block.map effect a = Block.map effect b := by
  apply block_eq
  · simpa only [Block.map_comp, Function.comp_def] using h.1
  · intro pos
    rw [Block.atPosition_map, Block.atPosition_map]
    have r := h.2 pos
    generalize a.atPosition pos = x, b.atPosition pos = y at r ⊢
    cases r with
    | none => rfl
    | some ht => exact congrArg some ht.1

theorem materialize_effects {interferes : Interference T} {scratch : Scratch T}
    (safe : ScratchSafe interferes scratch) (refl : ∀ loc, interferes loc loc)
    (b : AllocatedBlock T) (h : ValidSchedule interferes b) :
    Block.map scheduledEffect (schedule b) = Block.map (copyEffect scratch) (materialize b) := by
  have eq := (materialize_sound safe refl b h).effects
  rw [Block.map_comp, Block.map_comp] at eq
  exact eq

end CloverJIT
