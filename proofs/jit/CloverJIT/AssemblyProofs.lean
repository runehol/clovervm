import CloverJIT.Assembly
import CloverJIT.BlockProofs

namespace CloverJIT

variable {cfg : AllocatedCFG} {source : BlockId} {b : AllocatedBlock}

theorem original_presence (cfg : AllocatedCFG) (source : BlockId) :
    (lookupOriginal (transformCFG cfg) source).isSome = (cfg source).isSome := by
  simp [lookupOriginal, transformCFG]

/-- Projecting a terminator changes only its arm payloads. The constructor,
    original instruction ID and order of the two conditional arms are retained. -/
theorem original_structure (present : cfg source = some b) :
    lookupOriginal (transformCFG cfg) source = some
      { body := (materialize b).body
        beforeTerminator := (materialize b).beforeTerminator
        terminator := (materialize b).terminator.map fun arm e =>
          (lowerArm e).next source arm } := by
  simp only [lookupOriginal, transformCFG, present, Option.map_some,
    Function.comp_apply, assembleBlock]
  cases (materialize b).terminator <;> rfl

/-- Even before assuming an input graph is closed, the helper references
    are in one-to-one correspondence with the helpers that exist. -/
theorem helper_correspondence (out : EmissionCFG) (source owner : BlockId) (arm side : Arm) :
    nextAt out source arm = some (.helper owner side) ↔
      source = owner ∧ arm = side ∧ (lookupHelper out owner side).isSome := by
  have localArm : nextAt out source arm = some (.helper owner side) ↔
      source = owner ∧ arm = side ∧ (lookupHelper out source arm).isSome := by
    unfold nextAt lookupOriginal lookupHelper
    cases out source with
    | none => simp
    | some block =>
      simp only [Option.map_some, Option.bind_some, Terminator.atArm_map]
      cases block.terminator.atArm arm with
      | none => simp
      | some e => cases e <;> simp [LoweredArm.next, LoweredArm.helper]
  rw [localArm]
  apply and_congr_right
  intro hs
  apply and_congr_right
  intro ha
  rw [hs, ha]

/-- Specify the two lookups directly from the materialized copy lists.
    A missing arm yields neither a successor nor a helper. -/
theorem arm_routing (present : cfg source = some b) (arm : Arm) :
    let out := transformCFG cfg
    (nextAt out source arm, lookupHelper out source arm) =
      match (materialize b).terminator.atArm arm with
      | none => (none, none)
      | some e =>
        if e.moves .gpr = [] ∧ e.moves .simd = [] then
          (some (.original e.target), none)
        else
          (some (.helper source arm), some ⟨e.moves, e.target⟩) := by
  simp only [nextAt, original_structure present, lookupHelper, transformCFG, present,
    Option.map_some, Option.bind_some, Function.comp_apply, assembleBlock, Terminator.atArm_map]
  cases (materialize b).terminator.atArm arm with
  | none => rfl
  | some e =>
    simp [lowerArm]
    split <;> rfl

/-- Follow the actual projected target and recover the entire original edge. -/
theorem followArm_correct (present : cfg source = some b) (arm : Arm) :
    followArm (transformCFG cfg) source arm = (materialize b).terminator.atArm arm := by
  have route := arm_routing present arm
  unfold followArm
  cases he : (materialize b).terminator.atArm arm with
  | none =>
    simp [he] at route
    simp [route.1]
  | some e =>
    by_cases empty : e.moves .gpr = [] ∧ e.moves .simd = []
    · simp [he, empty] at route
      have moves : e.moves = fun _ => [] := by
        funext cls
        cases cls
        · exact empty.1
        · exact empty.2
      rw [route.1]
      change some (Edge.mk e.target (fun _ => [])) = some e
      rw [← moves]
    · simp [he, empty] at route
      simp [route.1, route.2]

/-- Read the copies from the projected CFG. On an edge, follow the
    terminator's actual successor rather than assuming a helper exists. -/
def copiesAt (out : EmissionCFG) (source : BlockId) (pos : Position) : Option Copies :=
  match pos with
  | .body i => (lookupOriginal out source).bind fun block => block.body[i]?.map Instruction.before
  | .beforeTerminator => (lookupOriginal out source).map Block.beforeTerminator
  | .edge arm => (followArm out source arm).map Edge.moves

theorem copiesAt_correct (present : cfg source = some b) (pos : Position) :
    copiesAt (transformCFG cfg) source pos = (materialize b).atPosition pos := by
  cases pos <;> simp [copiesAt, original_structure present, followArm_correct present,
    Block.atPosition]

/-- Compare the projected CFG directly with the input attachments at every
    position, including out-of-range body indices and absent arms. -/
theorem transformCFG_sound (present : cfg source = some b) (pos : Position)
    (cls : RegisterClass) :
    let observed := copiesAt (transformCFG cfg) source pos
    let phases := b.phasesAt cls pos
    observed.map (fun ops => copyEffect (ops cls)) = phases.map scheduledEffect ∧
      ∀ ops, observed = some ops → ∀ loc : ProgramLocation cls, UsesLocation (ops cls) loc.embed →
        ∃ ts, phases = some ts ∧ MentionsLocation ts loc := by
  dsimp only
  rw [copiesAt_correct present, ← schedule_coverage]
  obtain ⟨effects, locations⟩ := materialize_sound b
  constructor
  · have agree := congrArg (fun d : DescribedBlock => (d.atPosition pos).map (fun e => e cls))
      effects.symm
    simpa [Block.atPosition_map, Function.comp_def, describeSequence, describeCopies] using agree
  · intro ops ho loc used
    obtain ⟨s, hs, allowed⟩ := locations pos ops ho
    exact ⟨s cls, by rw [hs]; rfl, allowed cls loc used⟩

/-- Following one emitted arm preserves the allocated terminator's target. -/
theorem followArm_target (present : cfg source = some b) (arm : Arm) :
    (followArm (transformCFG cfg) source arm).map Edge.target =
      b.terminator.targets.atArm arm := by
  rw [followArm_correct present, ← materialize_preserves_terminator, Terminator.atArm_map]

def InputTargetsResolve (cfg : AllocatedCFG) : Prop :=
  ∀ source b, cfg source = some b → ∀ arm target,
    b.terminator.targets.atArm arm = some target → (cfg target).isSome

def Resolves (out : EmissionCFG) : EmissionBlockId → Prop
  | .original id => (lookupOriginal out id).isSome
  | .helper owner arm => (lookupHelper out owner arm).isSome

def EmittedTargetsResolve (out : EmissionCFG) : Prop :=
  (∀ source arm target, nextAt out source arm = some target → Resolves out target) ∧
  (∀ source arm helper, lookupHelper out source arm = some helper →
    Resolves out (.original helper.target))

private theorem final_target_resolves (closed : InputTargetsResolve cfg)
    (arm : Arm) (edge : Edge Copies)
    (followed : followArm (transformCFG cfg) source arm = some edge) :
    Resolves (transformCFG cfg) (.original edge.target) := by
  cases present : cfg source with
  | none => simp [followArm, nextAt, lookupOriginal, transformCFG, present] at followed
  | some b =>
    rw [Resolves, original_presence]
    apply closed source b present arm
    rw [← followArm_target present, followed]
    rfl

/-- Direct branches and helper exits inherit input closure. A branch into
    a helper resolves solely by the source/arm correspondence. -/
theorem transformCFG_targets (cfg : AllocatedCFG) (closed : InputTargetsResolve cfg) :
    EmittedTargetsResolve (transformCFG cfg) := by
  constructor
  · intro id arm target next
    cases target with
    | original t =>
      exact final_target_resolves (source := id) closed arm ⟨t, fun _ => []⟩
        (by simp [followArm, next])
    | helper owner side =>
      have refs := (helper_correspondence _ _ _ _ _).mp next
      exact refs.2.2
  · intro id arm helper found
    have next := (helper_correspondence (transformCFG cfg) id id arm arm).mpr
      ⟨rfl, rfl, by simp [found]⟩
    exact final_target_resolves (source := id) closed arm ⟨helper.target, helper.copies⟩
      (by simp [followArm, next, found])

end CloverJIT
