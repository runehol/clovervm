import CloverJIT.Assembly
import CloverJIT.BlockProofs
import CloverJIT.JointVerificationProofs

namespace CloverJIT

variable {T : Target} {cfg : AllocatedCFG T} {source : BlockId} {b : AllocatedBlock T}

theorem original_presence (cfg : AllocatedCFG T) (source : BlockId) :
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
  simp only [lookupOriginal, projectOriginal, transformCFG, present, Option.map_some,
    Function.comp_apply, assembleBlock]
  cases (materialize b).terminator <;> rfl

/-- Even before assuming an input graph is closed, the helper references
    are in one-to-one correspondence with the helpers that exist. -/
theorem helper_correspondence (out : EmissionCFG T) (source owner : BlockId) (arm side : Arm) :
    nextAt out source arm = some (.helper owner side) ↔
      source = owner ∧ arm = side ∧ (lookupHelper out owner side).isSome := by
  have localArm : nextAt out source arm = some (.helper owner side) ↔
      source = owner ∧ arm = side ∧ (lookupHelper out source arm).isSome := by
    unfold nextAt lookupOriginal lookupHelper
    cases out source with
    | none => simp
    | some block =>
      simp only [Option.map_some, Option.bind_some, projectOriginal, projectHelper, Terminator.atArm_map]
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
        if e.moves = [] then
          (some (.original e.target), none)
        else
          (some (.helper source arm), some ⟨e.moves, e.target⟩) := by
  simp only [nextAt, original_structure present, lookupHelper, projectHelper, transformCFG, present,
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
    by_cases empty : e.moves = []
    · simp [he, empty] at route
      rw [route.1]
      change some (Edge.mk e.target []) = some e
      rw [← empty]
    · simp [he, empty] at route
      simp [route.1, route.2]

/-- Read the copies from the projected CFG. On an edge, follow the
    terminator's actual successor rather than assuming a helper exists. -/
def copiesAt (out : EmissionCFG T) (source : BlockId) (pos : Position) : Option (Copies T) :=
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
theorem transformCFG_sound {interferes : Interference T} {scratch : Scratch T}
    (safe : ScratchSafe interferes scratch) (refl : ∀ loc, interferes loc loc)
    (present : cfg source = some b) (valid : ValidSchedule interferes b) (pos : Position) :
    Option.Rel Refines ((b.phasesAt pos).map ofSchedule)
      ((copiesAt (transformCFG cfg) source pos).map (ofCopies scratch)) := by
  rw [copiesAt_correct present, ← schedule_coverage]
  simpa only [Block.atPosition_map] using (materialize_sound safe refl b valid).2 pos

variable {s : Sequence T} {input : SparseState T} {scratch : Scratch T}

def needsHelper (summary : SymbolicState T) : Prop :=
  ∃ p src, changes summary p = some src

private theorem needsHelper_iff_changed (hs : SparseState.summarize (ofSchedule s) = some input) :
    needsHelper input.toSymbolic ↔ ∃ p, effect (ofSchedule s) p ≠ .program p := by
  unfold needsHelper
  apply exists_congr
  intro p
  simp only [changes, summarize_origins (JointVerification.summary_eq hs), execute_eq_origin,
    id_eq, effect]
  split <;> simp_all

/-- The input has only program keys. Cancelled writes can leave read
    requirements, but only a changed origin warrants a helper. -/
theorem needsHelper_iff_sparse (hs : SparseState.summarize (ofSchedule s) = some input) :
    needsHelper input.toSymbolic ↔ input.origins.entries ≠ [] := by
  rw [needsHelper_iff_changed hs]
  constructor
  · rintro ⟨p, changed⟩
    exact List.ne_nil_of_mem ((JointVerification.entry_iff hs p _).mpr ⟨changed, rfl⟩)
  · intro nonempty
    obtain ⟨⟨dst, src⟩, mem⟩ := List.exists_mem_of_ne_nil _ nonempty
    cases dst with
    | scratch r => exact (JointVerification.no_scratch_entry hs r src mem).elim
    | program p => exact ⟨p, ((JointVerification.entry_iff hs p src).mp mem).1⟩

/-- This prediction applies to any accepted copy order. -/
theorem verifyJoint_needsHelper {cs : Copies T}
    (hs : SparseState.summarize (ofSchedule s) = some input)
    (accepted : verifyJoint scratch s cs = true) :
    cs ≠ [] ↔ needsHelper input.toSymbolic := by
  rw [needsHelper_iff_changed hs, ne_eq, verifyJoint_empty_iff accepted, Classical.not_forall]

/-- Predict the actual helper lookup from the complete exit and arm attachments. -/
theorem helper_prediction {interferes : Interference T} {arm : Arm}
    (safe : ScratchSafe interferes scratch) (refl : ∀ loc, interferes loc loc)
    (present : cfg source = some b) (attached : b.phasesAt (.edge arm) = some s)
    (hs : SparseState.summarize (ofSchedule s) = some input) :
    (lookupHelper (transformCFG cfg) source arm).isSome ↔ input.origins.entries ≠ [] := by
  have valid : TypeConsistent s := (inferTypes_isSome_iff _).mp (by
    rw [inferTypes, JointVerification.summary_eq hs]; rfl)
  rw [← needsHelper_iff_sparse hs, ← verifyJoint_needsHelper hs
    (verifyJoint_lowerSequence safe refl s valid)]
  have moves : (materialize b).atPosition (.edge arm) = some (lowerSequence s) := by
    rw [materialize, Block.atPosition_map, schedule_coverage, attached]; rfl
  obtain ⟨edge, found, eq⟩ := Option.map_eq_some_iff.mp moves
  have route := arm_routing present arm
  by_cases empty : lowerSequence s = [] <;>
    simp [found, eq, empty] at route <;> simp [route.2, empty]

/-- Following one emitted arm preserves the allocated terminator's target. -/
theorem followArm_target (present : cfg source = some b) (arm : Arm) :
    (followArm (transformCFG cfg) source arm).map Edge.target =
      b.terminator.targets.atArm arm := by
  rw [followArm_correct present, ← materialize_preserves_terminator, Terminator.atArm_map]

def InputTargetsResolve (cfg : AllocatedCFG T) : Prop :=
  ∀ source b, cfg source = some b → ∀ arm target,
    b.terminator.targets.atArm arm = some target → (cfg target).isSome

def Resolves (out : EmissionCFG T) : EmissionBlockId → Prop
  | .original id => (lookupOriginal out id).isSome
  | .helper owner arm => (lookupHelper out owner arm).isSome

def EmittedTargetsResolve (out : EmissionCFG T) : Prop :=
  (∀ source arm target, nextAt out source arm = some target → Resolves out target) ∧
  (∀ source arm helper, lookupHelper out source arm = some helper →
    Resolves out (.original helper.target))

private theorem final_target_resolves (closed : InputTargetsResolve cfg)
    (arm : Arm) (edge : Edge (Copies T))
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
theorem transformCFG_targets (cfg : AllocatedCFG T) (closed : InputTargetsResolve cfg) :
    EmittedTargetsResolve (transformCFG cfg) := by
  constructor
  · intro id arm target next
    cases target with
    | original t =>
      exact final_target_resolves (source := id) closed arm ⟨t, []⟩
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
