import CloverJIT.Allocation.SplitAgreement
import CloverJIT.Allocation.EdgeOrigins
import CloverJIT.Allocation.EdgeValues
import CloverJIT.Allocation.EdgeTyping
import CloverJIT.Allocation.IncomingTyping
import CloverJIT.Allocation.ValidSequences
import CloverJIT.Allocation.BlockPlacement
import CloverJIT.Allocation.SplitPlacement
import CloverJIT.Allocation.EdgePlacement
import CloverJIT.Allocation.Materialization
import CloverJIT.Allocation.MaterializedAgreement
import CloverJIT.Allocation.EntryOrigins
import CloverJIT.Allocation.EntryAgreement
import CloverJIT.Allocation.DefinitionWrites
import CloverJIT.Allocation.Provenance
import CloverJIT.Allocation.Correctness
import CloverJIT.Allocation.UseAgreement
import CloverJIT.Allocation.Definitions
import CloverJIT.Allocation.FeasibilityExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def layout : FrameLayout target := fun _ slot => ⟨-8 * (slot.index + 1 : Int)⟩
private abbrev Loc := Location target .gpr64
private def reg (i : Fin 8) : Loc := .physical (.reg ⟨i⟩)
private def part (i j : Nat) (p : Option Position) (loc : Loc) : Slice target .gpr64 :=
  ⟨i, j, p, some loc⟩

private def single (os : List Occ) (ss : List (Slice target .gpr64)) :
    Assignment (T := target) #[⟨.gpr64, os⟩] where
  slices i := by
    have eq : i = ⟨0, by simp⟩ := Subsingleton.elim (α := Fin 1) i 0
    subst i
    exact ss

private def copies {K : Type} (groups : List (K × List (Transfer target))) :=
  groups.map fun (key, ts) =>
    (key, ts.map fun (t : Transfer target) => (t.dst.storage, t.src.storage))

private def x (i : Fin 8) := (reg i |>.project layout).storage

private def splitEffect (pub : Publication target) (unique : pub.UniqueDestinations)
    (p : Position) := scheduledEffect (pub.splitSequence unique p)

-- Both copies read x1 even though the middle use was assigned to x0.
private def fanScan : LiveRangeScan target := ⟨[range [param, input, repeated]], []⟩
private def fan := single [param, input, repeated]
  [part 0 1 none (reg 1), part 1 2 (some 2) (reg 0), part 2 3 (some 2) (reg 2)]

example : fan.Valid machine := by decide
private def fanPub := fan.publish layout (scan := fanScan) (a := machine)
  (by decide) (pack_correct machine fanScan (by decide) []) (by decide) (by decide)

-- The two receiving slices begin at 2, but neither defines a value.
#guard (fanPub.definitionWrites fanScan 2).isEmpty
#guard copies fanPub.splits == [(2, [(x 0, x 1), (x 2, x 1)])]
private theorem fanUnique : fanPub.UniqueDestinations := by constructor <;> decide
example :
    let reads := fanPub.provenanceAfter fanScan fanUnique 2
    reads (.program (x 0)) = some param.anchor ∧
    reads (.program (x 2)) = some param.anchor := by decide

#guard (fanPub.splitSequence fanUnique 2).map (·.assignments.length) == [2]
#guard (fanPub.splitSequence fanUnique 4).isEmpty
example : splitEffect fanPub fanUnique 2 (x 0) = .program (x 1) ∧
    splitEffect fanPub fanUnique 2 (x 2) = .program (x 1) := by decide

#guard fanPub.occurrences.map (fun (k, l) => (k, l.snd.storage)) ==
  [(param.anchor, x 1), (input.anchor, x 0), (repeated.anchor, x 2)]

-- The second operand reads the parameter in x2 immediately after the
-- transfer at its own position, independently of the first operand in x0.
example {V : Type} (values : OccurrenceAnchor → V) (physical : AnyStorage target → V)
    (agree : fan.Agrees layout (fun _ => values) physical (Run.availableAfter 2)) :
    physical (.program (x 2)) = values param.anchor := by
  obtain ⟨d, head, loc, _, lookup, read⟩ := Assignment.use_observes_definition
    (s := fan) (range := range [param, input, repeated]) (u := repeated)
    (by decide) (pack_correct machine fanScan (by decide) []) (by decide) (by decide)
    List.mem_cons_self (.tail _ (.tail _ List.mem_cons_self)) rfl agree
  change some param = some d at head
  change some ⟨.gpr64, (reg 2).project layout⟩ = some loc at lookup
  rw [← Option.some.inj head, ← Option.some.inj lookup] at read
  exact read

-- The first receipt keeps x1. Its origin remains in the assignment,
-- but publication emits only the second receipt, still reading x1.
private def keep := single [param, input, repeated]
  [part 0 1 none (reg 1), part 1 2 (some 2) (reg 1), part 2 3 (some 2) (reg 2)]
example : keep.Valid machine := by decide
private def keepPub := keep.publish layout (scan := fanScan) (a := machine)
  (by decide) (pack_correct machine fanScan (by decide) []) (by decide) (by decide)

#guard keep.originKeys layout == [(1, x 1), (2, x 1), (2, x 2)]
#guard copies keepPub.splits == [(2, [(x 2, x 1)])]

private theorem keepUnique : keepPub.UniqueDestinations := by constructor <;> decide
example : splitEffect keepPub keepUnique 2 (x 1) = .program (x 1) ∧
    splitEffect keepPub keepUnique 2 (x 2) = .program (x 1) := by decide

-- A retained Early use keeps the source occupied during the copy.
private def retained := single [param, input, repeated]
  [part 0 2 none (reg 1), part 2 3 (some 2) (reg 2)]
example : retained.Valid machine := by decide

private theorem retainedLayout : FrameLayoutLaws machine retained layout := by
  have regs : retained.occupants =
      [⟨.gpr64, reg 1, [⟨1, 3⟩]⟩, ⟨.gpr64, reg 2, [⟨2, 3⟩]⟩] := rfl
  constructor <;> intros <;>
    simp only [Assignment.UsesLocation, regs, List.mem_cons, List.not_mem_nil,
      or_false, reg] at * <;> grind

private theorem retained_before {V : Type} (expected : target.AllocationType → OccurrenceAnchor → V)
    {physical : AnyStorage target → V}
    (inputValue : physical (.program (x 1)) = expected .gpr64 param.anchor) :
    retained.Agrees layout expected physical (Run.availableBefore 2) := by
  intro i sl out mem l loc r hr avail k q supply
  have eq : i = ⟨0, by decide⟩ := Subsingleton.elim (α := Fin 1) i 0
  subst i
  change (sl, out) ∈ [(part 0 2 none (reg 1), some 2), (part 2 3 (some 2) (reg 2), none)] at mem
  rcases List.mem_cons.mp mem with h | h
  · cases h
    cases loc
    change r ∈ [⟨.definition param.anchor 1, 3⟩] at hr
    cases List.mem_singleton.mp hr
    cases supply
    exact inputValue
  · cases List.mem_singleton.mp h
    change r ∈ [⟨.incoming 2, 3⟩] at hr
    cases List.mem_singleton.mp hr
    exact (Nat.lt_irrefl 2 avail.1).elim

-- Only x1 must already be typed. The previous type of x2 is irrelevant.
example (σ : Typing target) (inputType : σ (.program (x 1)) = some .gpr64) :
    let pub := retained.publish layout (scan := fanScan) (a := machine)
      (by decide) (pack_correct machine fanScan (by decide) []) (by decide) (by decide)
    let trace := ofSchedule (pub.splitSequence (by constructor <;> decide) 2)
    TraceReads σ trace ∧ execute σ trace (.program (x 2)) = some .gpr64 := by
  have before := retained_before (physical := σ) expectedType inputType
  obtain ⟨reads, agree⟩ := Assignment.split_typing machineLaws retainedLayout (by decide)
    (pack_correct machine fanScan (by decide) []) (by decide) (by decide) (by decide) before
  exact ⟨reads, agree 0 (part 2 3 (some 2) (reg 2)) none (.tail _ List.mem_cons_self) _ rfl
    ⟨.incoming 2, 3⟩ List.mem_cons_self ⟨by decide, by decide, .inr rfl⟩ _ 1 rfl⟩

-- The only input fact is the parameter in x1. The retained use and the
-- receiving use both see it, regardless of the old contents of x2.
example {V : Type} (values : OccurrenceAnchor → V) (physical : AnyStorage target → V)
    (inputValue : physical (.program (x 1)) = values param.anchor) :
    let pub := retained.publish layout (scan := fanScan) (a := machine)
      (by decide) (pack_correct machine fanScan (by decide) []) (by decide) (by decide)
    let seq := pub.splitSequence (by constructor <;> decide) 2
    let after := execute physical (ofSchedule seq)
    after (.program (x 1)) = values param.anchor ∧ after (.program (x 2)) = values param.anchor := by
  have before := retained_before (physical := physical) (fun _ => values) inputValue
  have agree := Assignment.split_preserves_agreement machineLaws retainedLayout (by decide)
    (pack_correct machine fanScan (by decide) []) (by decide) (by decide) (by decide) before
  exact ⟨agree 0 (part 0 2 none (reg 1)) (some 2) List.mem_cons_self _ rfl
      ⟨.definition param.anchor 1, 3⟩ List.mem_cons_self ⟨by decide, by decide, .inl (by decide)⟩
      _ 1 rfl,
    agree 0 (part 2 3 (some 2) (reg 2)) none (.tail _ List.mem_cons_self) _ rfl
      ⟨.incoming 2, 3⟩ List.mem_cons_self ⟨by decide, by decide, .inr rfl⟩ _ 1 rfl⟩

-- Read the second operand from the copies actually attached to the first
-- body instruction. Only the incoming parameter in x1 is constrained.
example {V : Type} (values : OccurrenceAnchor → V) (physical : AnyStorage target → V)
    (inputValue : physical (.program (x 1)) = values param.anchor) :
    let pub := retained.publish layout (scan := fanScan) (a := machine)
      (by decide) (pack_correct machine fanScan (by decide) []) (by decide) (by decide)
    let shape : BlockShape := ⟨[⟨1⟩], .terminal ⟨2⟩⟩
    let placed := pub.placeBlock (by constructor <;> decide) 0 shape
    ∃ cs, (materialize placed).atPosition (.body 0) = some cs ∧
      execute physical (ofCopies scratch cs) (.program (x 2)) = values param.anchor := by
  intro pub shape placed
  have before := retained_before (physical := physical) (fun _ => values) inputValue
  obtain ⟨cs, found, reads⟩ := Assignment.materialized_use_observes_definition
    machineLaws retainedLayout (by decide) (pack_correct machine fanScan (by decide) [])
    (by decide) (by decide) 0 shape (by intro arm e hit; cases arm <;> cases hit)
    0 (by decide) rfl before (range := range [param, input, repeated]) List.mem_cons_self
    (u := repeated) (.tail _ (.tail _ List.mem_cons_self)) rfl
  obtain ⟨d, head, loc, _, lookup, read⟩ := reads _ (.inl ⟨rfl, rfl⟩)
  change some param = some d at head
  change some ⟨.gpr64, (reg 2).project layout⟩ = some loc at lookup
  rw [← Option.some.inj head, ← Option.some.inj lookup] at read
  exact ⟨cs, found, read⟩

-- With no body the terminator receives the copies. The Late operand in
-- x2 must survive an Early definition in x0.
private def lateInput : Occ := { input with position := 3 }
private def earlyResult : Occ := { result with position := 2 }
private def lateScan : LiveRangeScan target := ⟨[range [param, lateInput], range [earlyResult]], []⟩
private def lateAssignment : Assignment (pack lateScan []) where
  slices i := by
    match i with
    | ⟨0, _⟩ => exact [part 0 1 none (reg 1), part 1 2 (some 2) (reg 2)]
    | ⟨1, _⟩ => exact [part 0 1 none (reg 0)]
    | ⟨n+2, h⟩ => exact False.elim (by change n + 2 < 2 at h; omega)

private theorem lateLayout : FrameLayoutLaws machine lateAssignment layout := by
  have regs : lateAssignment.occupants =
      [⟨.gpr64, reg 1, [⟨1, 2⟩]⟩, ⟨.gpr64, reg 2, [⟨2, 4⟩]⟩, ⟨.gpr64, reg 0, [⟨2, 4⟩]⟩] := rfl
  constructor <;> intros <;>
    simp only [Assignment.UsesLocation, regs, List.mem_cons, List.not_mem_nil,
      or_false, reg] at * <;> grind

-- The Early definition becomes visible at Late. It does not overwrite
-- the parameter copied to x2 at the Early boundary.
private def latePub := lateAssignment.publish layout (a := machine) (scan := lateScan)
  (by decide) (pack_correct machine lateScan (by decide) []) (by decide) (by decide)

private theorem lateUnique : latePub.UniqueDestinations := by constructor <;> decide

example : latePub.UsesObserveDefinitions lateScan lateUnique :=
  Assignment.published_uses_observe_definitions machineLaws lateLayout (by decide)
    (pack_correct machine lateScan (by decide) []) (by decide) (by decide)

example : latePub.provenanceAfter lateScan lateUnique 2 (.program (x 0)) = none ∧
    latePub.provenanceAfter lateScan lateUnique 3 (.program (x 0)) = some earlyResult.anchor ∧
    latePub.provenanceAfter lateScan lateUnique 3 (.program (x 2)) = some param.anchor := by decide

example {V : Type} (values : OccurrenceAnchor → V) (physical : AnyStorage target → V)
    (before : lateAssignment.Agrees layout (fun _ => values) physical (Run.availableBefore 2)) :
    let pub := lateAssignment.publish layout (a := machine) (scan := lateScan)
      (by decide) (pack_correct machine lateScan (by decide) []) (by decide) (by decide)
    let shape : BlockShape := ⟨[], .terminal ⟨1⟩⟩
    let placed := pub.placeBlock (by constructor <;> decide) 0 shape
    ∃ cs, (materialize placed).atPosition .beforeTerminator = some cs ∧
      ∃ after, lateAssignment.DefinitionsApplied layout 2 (fun _ => values)
        (execute physical (ofCopies scratch cs)) after ∧
        after (.program (x 2)) = values param.anchor ∧
        after (.program (x 0)) = values earlyResult.anchor := by
  intro pub shape placed
  obtain ⟨cs, found, reads⟩ := Assignment.materialized_use_observes_definition
    machineLaws lateLayout (by decide) (pack_correct machine lateScan (by decide) [])
    (by decide) (by decide) 0 shape (by intro arm e hit; cases arm <;> cases hit)
    0 (by decide) rfl before (range := range [param, lateInput]) List.mem_cons_self
    (u := lateInput) (.tail _ List.mem_cons_self) rfl
  have defs := Assignment.published_definitionsApplied (s := lateAssignment) (frame := layout)
    (by decide) (pack_correct machine lateScan (by decide) []) (by decide) (by decide)
    (by decide) 2 (fun _ => values)
    (execute physical (ofCopies scratch cs))
  obtain ⟨d, head, loc, _, lookup, read⟩ := reads _ (.inr ⟨rfl, defs⟩)
  change some param = some d at head
  change some ⟨.gpr64, (reg 2).project layout⟩ = some loc at lookup
  rw [← Option.some.inj head, ← Option.some.inj lookup] at read
  exact ⟨cs, found, _, defs, read, defs.writes (i := ⟨1, by decide⟩)
    (r := ⟨.definition earlyResult.anchor 2, 4⟩) (k := earlyResult.anchor) (by decide) rfl⟩

-- The empty bridge has no anchor. It still contributes a store and a
-- reload. The argument and parameter already agree, so the edge vanishes.
private def gapScan : LiveRangeScan target := ⟨[range [param, argument 0]], [edge 0]⟩
private def gap := single [param, argument 0]
  [part 0 1 none (reg 1), part 1 1 (some 2) (.spill ⟨8, 0⟩), part 1 2 (some 6) (reg 1)]
example : gap.Valid machine := by decide
private def gapPub := gap.publish layout (scan := gapScan) (a := machine)
  (by decide) (pack_correct machine gapScan (by decide) []) (by decide) (by decide)

#guard copies gapPub.splits ==
  [(2, [(.stack (-8) 8, x 1)]), (6, [(x 1, .stack (-8) 8)])]
#guard gapPub.occurrences.length == 2 && gapPub.edges.isEmpty

private theorem gapUnique : gapPub.UniqueDestinations := by constructor <;> decide
example : gapPub.provenanceBefore gapScan gapUnique 6 (.program (.stack (-8) 8)) =
      some param.anchor ∧
    gapPub.provenanceAfter gapScan gapUnique 6 (.program (x 1)) = some param.anchor := by decide

example : splitEffect gapPub gapUnique 2 (.stack (-8) 8) = .program (x 1) ∧
    splitEffect gapPub gapUnique 4 (.stack (-8) 8) = .program (.stack (-8) 8) ∧
    splitEffect gapPub gapUnique 6 (x 1) = .program (.stack (-8) 8) := by decide

-- The backedge supplies the parameter even though its copy is omitted.
private theorem gapEntry : gapScan.EntryComplete ⟨0⟩ 6 1 := by
  intro r hr i _ _
  cases List.mem_singleton.mp hr
  exact ⟨param, rfl, rfl, (argument 0).anchor, List.mem_cons_self⟩

example {x : Slice target .gpr64} {out : Option Position} {r : Run}
    (mem : (x, out) ∈ Slice.withOutgoing (gap.slices 0))
    (run : r ∈ x.runs [param, argument 0] out) (here : r.interval.contains 1) :
    r.origin = .definition param.anchor 1 := by
  have part : gap.Partitioned := by decide
  obtain ⟨arg, key, bound, org⟩ := ValidPartition.entry_origin (by decide)
    (pack_correct machine gapScan (by decide) []) gapEntry (Array.getElem_mem (i := 0) (by decide))
    (part 0) mem run here
  change (⟨⟨0⟩, arg, key, 6, 1⟩ : EdgeBinding) ∈ [⟨⟨0⟩, (argument 0).anchor, param.anchor, 6, 1⟩] at bound
  cases List.mem_singleton.mp bound
  exact org

-- The empty spill slice covers 3. The original range began at 1, so 3
-- cannot be a block entry even though there is no occurrence there.
example : ¬ gapScan.EntryComplete ⟨0⟩ 6 3 := by
  intro complete
  obtain ⟨d, head, pos, _⟩ := complete (range [param, argument 0]) List.mem_cons_self
    ⟨1, 7⟩ rfl (by decide)
  change some param = some d at head
  cases Option.some.inj head
  contradiction

-- Well-formedness alone allows the scanner to omit a required binding.
private def missingEdge : LiveRangeScan target := ⟨[range [param]], []⟩
example : WellFormed machine missingEdge := by decide
example : ¬ missingEdge.EntryComplete ⟨0⟩ 6 1 := by
  intro complete
  obtain ⟨_, _, _, _, mem⟩ := complete (range [param]) List.mem_cons_self ⟨1, 2⟩ rfl (by decide)
  contradiction

-- Both loop parameters are live at entry. The attempted cross-merges
-- fail. Arm 0 swaps them and arm 1 passes them back unchanged.
private def second : Occ := { param with anchor := .result ⟨5⟩ }
private def swapScan : LiveRangeScan target :=
  ⟨[range [param, argument 0, argument 1], range [second, argument 0 1, argument 1 1]],
    [.blockEdge ⟨0⟩ (argument 0).anchor second.anchor, edge 0 1, edge 1,
     .blockEdge ⟨1⟩ (argument 1 1).anchor second.anchor]⟩

private def swapWith (requests : List MergeRequest) : Assignment (pack swapScan requests) where
  slices i :=
    let loc : Location target (pack swapScan requests)[i].allocationType :=
      .physical (.reg ⟨if i.val == 0 then 0 else 1⟩)
    [{ Slice.whole (pack swapScan requests)[i] with location := some loc }]

#guard Id.run do
  let requests := swapScan.connections.map Connection.request
  let swap := swapWith requests
  if valid : swap.Valid machine then
    if done : swap.Complete then
      let pub := swap.publish layout (scan := swapScan) (a := machine)
        (by decide) (pack_correct machine swapScan (by decide) _) valid.1 done
      return (pack swapScan requests).size == 2 && pub.splits.isEmpty &&
        copies pub.edges == [(⟨0⟩, [(x 1, x 0), (x 0, x 1)])]
  return false

-- The value proof uses the same two bundles directly, without asking
-- the kernel to reduce the failed merge attempts checked above.
private def swap := swapWith []
private theorem swapPacked : PackingCorrect machine swapScan (pack swapScan []) :=
  pack_correct machine swapScan (by decide) _
private theorem swapValid : swap.Valid machine := by decide
private theorem swapDone : swap.Complete := by decide
private def swapPub := swap.publish layout (by decide) swapPacked swapValid.1 swapDone
example :
    let after := Publication.applyDefinitions (fun _ k => some k)
      (swapPub.definitionWrites swapScan 1) (fun _ => some input.anchor)
    after (.program (x 0)) = some param.anchor ∧
    after (.program (x 1)) = some second.anchor ∧
    after (.program (x 2)) = some input.anchor := by decide

private theorem swapUnique : swapPub.UniqueDestinations := by constructor <;> decide

private theorem swapLayout : FrameLayoutLaws machine swap layout := by
  have regs : swap.occupants =
      [⟨.gpr64, reg 0, [⟨1, 7⟩]⟩, ⟨.gpr64, reg 1, [⟨1, 7⟩]⟩] := rfl
  constructor <;> intros <;>
    simp only [Assignment.UsesLocation, regs, List.mem_cons, List.not_mem_nil,
      or_false, reg] at * <;> grind

-- The same predecessor values feed both arms. The swap reads both old
-- parameter values, while the other arm has no emitted moves.
example {V : Type} {values : OccurrenceAnchor → V} {before : AnyStorage target → V}
    (agree : swap.Agrees layout (fun _ => values) before (Run.availableAfter 6)) :
    let after := fun e => execute before (ofSchedule (swapPub.edgeSequence swapUnique e))
    after ⟨0⟩ (.program (x 1)) = values param.anchor ∧
    after ⟨0⟩ (.program (x 0)) = values second.anchor ∧
    after ⟨1⟩ (.program (x 0)) = values param.anchor ∧
    after ⟨1⟩ (.program (x 1)) = values second.anchor := by
  obtain ⟨d, head, dst, _, hit, val⟩ :=
    Assignment.edge_use_value machineLaws swapLayout (by decide) swapPacked
      swapValid.1 swapValid.2.2 swapDone (e := ⟨0⟩) (param := second.anchor)
    (r := range [param, argument 0, argument 1]) (u := argument 0)
    List.mem_cons_self (.tail _ List.mem_cons_self) rfl (by decide) agree
  change some param = some d at head
  change some ⟨.gpr64, (reg 1).project layout⟩ = some dst at hit
  rw [← Option.some.inj head, ← Option.some.inj hit] at val
  obtain ⟨d', head', dst', _, hit', val'⟩ :=
    Assignment.edge_use_value machineLaws swapLayout (by decide) swapPacked
      swapValid.1 swapValid.2.2 swapDone (e := ⟨0⟩) (param := param.anchor)
    (r := range [second, argument 0 1, argument 1 1]) (u := argument 0 1)
    (.tail _ List.mem_cons_self) (.tail _ List.mem_cons_self) rfl (by decide) agree
  change some second = some d' at head'
  change some ⟨.gpr64, (reg 0).project layout⟩ = some dst' at hit'
  rw [← Option.some.inj head', ← Option.some.inj hit'] at val'
  -- Arm 1 leaves both registers unchanged. Its x0 reads the same incoming
  -- source as arm 0's x1, and conversely for x1.
  exact ⟨val, val', val, val'⟩

-- Re-entering the same block reuses both anchors. Arm 0 swaps the
-- parameter values on each traversal and arm 1 leaves them unchanged.
private def loopValues (i j : Nat) (_ : target.AllocationType) (k : OccurrenceAnchor) : Nat :=
  if k = param.anchor then i else if k = second.anchor then j else 0

private theorem swapValues (i j : Nat) :
    swapScan.EdgeValuesAgree ⟨0⟩ (loopValues i j) (loopValues j i) := by
  simp [LiveRangeScan.EdgeValuesAgree, swapScan, LiveRangeScan.edgeBindings,
    LiveRangeScan.endpoint, edge, range, argument, second, param, loopValues]

example : swapScan.EdgeValuesAgree ⟨0⟩ (loopValues 10 20) (loopValues 20 10) :=
  swapValues 10 20

example : swapScan.EdgeValuesAgree ⟨0⟩ (loopValues 20 10) (loopValues 10 20) :=
  swapValues 20 10

private theorem keepValues (i j : Nat) :
    swapScan.EdgeValuesAgree ⟨1⟩ (loopValues i j) (loopValues i j) := by
  simp [LiveRangeScan.EdgeValuesAgree, swapScan, LiveRangeScan.edgeBindings,
    LiveRangeScan.endpoint, edge, range, argument, second, param, loopValues]

example : ¬ swapScan.EdgeValuesAgree ⟨0⟩ (loopValues 10 20) (loopValues 10 20) := by
  intro passing
  have wrong := passing ⟨⟨0⟩, (argument 0).anchor, second.anchor, 6, 1⟩ List.mem_cons_self rfl
    (range [param, argument 0, argument 1]) List.mem_cons_self
    (.tail _ List.mem_cons_self) param rfl
  contradiction

-- The published destination of the first binding receives the successor's
-- value for the second parameter, even though the anchor also exists before.
example {before : AnyStorage target → Nat}
    (agree : swap.Agrees layout (loopValues 10 20) before (Run.availableAfter 6)) :
    execute before (ofSchedule (swapPub.edgeSequence swapUnique ⟨0⟩)) (.program (x 1)) = 10 := by
  obtain ⟨dst, hit, read⟩ := Assignment.edge_parameter_agreement machineLaws swapLayout
    (by decide) swapPacked swapValid.1 swapValid.2.2 swapDone
    (b := ⟨⟨0⟩, (argument 0).anchor, second.anchor, 6, 1⟩) List.mem_cons_self
    (swapValues 10 20) agree
  change some ⟨.gpr64, (reg 1).project layout⟩ = some dst at hit
  rw [← Option.some.inj hit] at read
  exact read

-- Both backedges establish the full invariant at the first instruction.
-- No additional definition step or transfer at block entry is needed.
private theorem swapEntry : swapScan.EntryComplete ⟨0⟩ 6 1 := by
  intro r hr _ _ _
  rcases List.mem_cons.mp hr with rfl | hr
  · exact ⟨param, rfl, rfl, (argument 0 1).anchor, .tail _ List.mem_cons_self⟩
  · cases List.mem_singleton.mp hr
    exact ⟨second, rfl, rfl, (argument 0).anchor, List.mem_cons_self⟩

private theorem keepEntry : swapScan.EntryComplete ⟨1⟩ 6 1 := by
  intro r hr _ _ _
  rcases List.mem_cons.mp hr with rfl | hr
  · exact ⟨param, rfl, rfl, (argument 1).anchor, .tail _ (.tail _ List.mem_cons_self)⟩
  · cases List.mem_singleton.mp hr
    exact ⟨second, rfl, rfl, (argument 1 1).anchor,
      .tail _ (.tail _ (.tail _ List.mem_cons_self))⟩

example (i j : Nat) {before : AnyStorage target → Nat}
    (agree : swap.Agrees layout (loopValues i j) before (Run.availableAfter 6)) :
    let after := execute before (ofSchedule (swapPub.edgeSequence swapUnique ⟨0⟩))
    swap.Agrees layout (loopValues j i) after (Run.availableBefore 2) ∧
    swap.Agrees layout (loopValues i j) before (Run.availableBefore 2) := by
  exact ⟨Assignment.successor_entry_agreement machineLaws swapLayout (by decide)
      swapPacked swapValid swapDone swapEntry (swapValues i j) agree,
    Assignment.successor_entry_agreement machineLaws swapLayout (by decide)
      swapPacked swapValid swapDone keepEntry (keepValues i j) agree⟩

-- The same typing proof handles the swap and the empty identity schedule.
example {σ : Typing target}
    (agree : swap.Agrees layout expectedType σ (Run.availableAfter 6)) :
    let after := execute σ (ofSchedule (swapPub.edgeSequence swapUnique ⟨0⟩))
    swap.Agrees layout expectedType after (Run.availableBefore 2) ∧
    swap.Agrees layout expectedType σ (Run.availableBefore 2) := by
  exact ⟨Assignment.successor_entry_typing machineLaws swapLayout (by decide)
      swapPacked swapValid swapDone swapEntry agree,
    Assignment.successor_entry_typing machineLaws swapLayout (by decide)
      swapPacked swapValid swapDone keepEntry agree⟩

-- Swap at exit. Arm 0 now needs only identities. Arm 1 swaps back,
-- so composition cancels both phases but both reads must still be valid.
private def exitSwap : Assignment (pack swapScan []) where
  slices i := by
    match i with
    | ⟨0, _⟩ => exact [part 0 1 none (reg 0), part 1 3 (some 6) (reg 1)]
    | ⟨1, _⟩ => exact [part 0 1 none (reg 1), part 1 3 (some 6) (reg 0)]
    | ⟨n+2, h⟩ => exact False.elim (by change n + 2 < 2 at h; omega)

private theorem exitValid : exitSwap.Valid machine := by decide
private theorem exitDone : exitSwap.Complete := by decide
private def exitPub := exitSwap.publish layout (by decide) swapPacked exitValid.1 exitDone
private theorem exitUnique : exitPub.UniqueDestinations := by constructor <;> decide
private def arm (e : BlockEdgeId) :=
  exitPub.splitSequence exitUnique 6 ++ exitPub.edgeSequence exitUnique e

private theorem exitLayout : FrameLayoutLaws machine exitSwap layout := by
  have regs : exitSwap.occupants =
      [⟨.gpr64, reg 0, [⟨1, 6⟩]⟩, ⟨.gpr64, reg 1, [⟨6, 7⟩]⟩,
       ⟨.gpr64, reg 1, [⟨1, 6⟩]⟩, ⟨.gpr64, reg 0, [⟨6, 7⟩]⟩] := rfl
  constructor <;> intros <;>
    simp only [Assignment.UsesLocation, regs, List.mem_cons, List.not_mem_nil,
      or_false, reg] at * <;> grind

example : exitPub.EdgesObserveDefinitions swapScan exitUnique :=
  Assignment.published_edges_observe_definitions machineLaws exitLayout (by decide)
    swapPacked exitValid exitDone

-- Read the published parameter locations in binding order. Both arms
-- target the same two parameters but deliver opposite definitions.
example :
    (swapScan.edgeBindings.map fun b => (b.parameter, do
      let dst ← exitPub.occurrences.lookup b.parameter
      exitPub.edgeProvenance swapScan exitUnique b (.program dst.2.storage))) =
      [(second.anchor, some param.anchor), (param.anchor, some second.anchor),
       (param.anchor, some param.anchor), (second.anchor, some second.anchor)] := by decide

example : (arm ⟨0⟩).length = 1 ∧ (arm ⟨1⟩).length = 2 ∧
    (compose (arm ⟨1⟩)).val.assignments = [] := ⟨rfl, rfl, rfl⟩

example : ¬ TraceReads (fun _ => none) (ofSchedule (arm ⟨1⟩)) := by
  intro reads
  have bad := reads.1 _ List.mem_cons_self
  contradiction

example {σ : Typing target}
    (before : exitSwap.Agrees layout expectedType σ (Run.availableBefore 6)) :
    TraceReads σ (ofSchedule (arm ⟨0⟩)) ∧ TraceReads σ (ofSchedule (arm ⟨1⟩)) ∧
      TraceReads σ (ofSchedule (arm ⟨2⟩)) := by
  have wf : WellFormed machine swapScan := by decide
  have check (e : BlockEdgeId) :=
    Assignment.exit_edge_typing (e := e) wf swapPacked exitValid.1 exitDone
      (s := exitSwap) (frame := layout) (scratch := scratch) (σ := σ) (exit := 6)
  exact ⟨check ⟨0⟩ (LiveRangeScan.common_exit wf
      (b := ⟨⟨0⟩, (argument 0).anchor, second.anchor, 6, 1⟩) List.mem_cons_self)
      machineLaws exitLayout exitValid.2.2 before,
    check ⟨1⟩ (LiveRangeScan.common_exit wf
      (b := ⟨⟨1⟩, (argument 1).anchor, param.anchor, 6, 1⟩) (.tail _ (.tail _ List.mem_cons_self)))
      machineLaws exitLayout exitValid.2.2 before,
    -- No binding on this arm. Only the common exit transfer remains.
    check ⟨2⟩ (by decide) machineLaws exitLayout exitValid.2.2 before⟩

-- The standalone swap and both phases of the cancelling arm meet the
-- materializer contract without an external typing assumption.
example : ValidSequence machine.interferes (exitPub.splitSequence exitUnique 6) :=
  Assignment.split_validSequence machineLaws exitLayout (by decide) swapPacked
    exitValid exitDone 6

example : ValidSequence machine.interferes (arm ⟨1⟩) :=
  Assignment.exit_edge_validSequence machineLaws exitLayout (by decide) swapPacked
    exitValid exitDone 6 ⟨1⟩ (by decide)

-- Both arms return to block zero. Their distinct edge IDs select different
-- phases following the same exit swap.
private def loopShape : BlockShape :=
  ⟨[⟨0⟩], .conditionalBranch ⟨1⟩ ⟨⟨0⟩, ⟨0⟩⟩ ⟨⟨0⟩, ⟨1⟩⟩⟩

-- The same numbering reserves an exit pair even on a terminal block.
private def terminalShape : BlockShape := ⟨[⟨0⟩], .terminal ⟨1⟩⟩

example : terminalShape.stop 0 = 6 ∧ loopShape.stop 0 = 7 ∧
    terminalShape.width = loopShape.width := by decide

private theorem loopContained : swapScan.RangesContained [loopShape] := by
  intro r hr interval hit
  refine ⟨0, loopShape, rfl, ?_⟩
  simp [swapScan] at hr
  rcases hr with rfl | rfl <;> cases hit <;> decide

-- The common exit phase must prefix the schedule at its numbered position.
example : ∀ moves, (6, moves) ∈ exitPub.splits →
    ∃ j : Nat, ∃ b placed pos seq rest, [loopShape][j]? = some b ∧
      b.boundary (([loopShape].take j).map BlockShape.width).sum pos = 6 ∧
      (exitPub.placeBlocks exitUnique [loopShape])[j]? = some placed ∧
      (schedule placed).atPosition pos = some seq ∧
      seq.map ParallelTransfer.assignments = moves :: rest :=
  Assignment.published_split_placed machineLaws exitLayout (by decide)
    swapPacked exitValid exitDone loopContained 6

-- The use at 6 lies beyond the terminal block's last instruction.
example : ¬ gapScan.RangesContained [terminalShape] := by
  intro contained
  obtain ⟨i, b, hit, _, hi⟩ := contained _ List.mem_cons_self ⟨1, 7⟩ rfl
  cases i with
  | zero => cases hit; exact (by decide : ¬ 7 ≤ 6) hi
  | succ i => simp at hit

-- A definition at 1 and a use at 8 straddle the next block's entry at 6.
private def across : LiveRangeScan target :=
  ⟨[range [param, { input with position := 8 }]], []⟩
private def emptyBody : BlockShape := ⟨[], .terminal ⟨1⟩⟩

example : WellFormed machine across ∧ Feasible machine across := by decide
example : ¬ across.RangesContained [emptyBody, emptyBody] := by
  intro contained
  obtain ⟨i, b, hit, lo, hi⟩ := contained _ List.mem_cons_self ⟨1, 9⟩ rfl
  match i with
  | 0 => cases hit; exact (by decide : ¬ 9 ≤ 4) hi
  | 1 => cases hit; exact (by decide : ¬ 6 ≤ 1) lo
  | i + 2 => simp at hit

private theorem loopExit : loopShape.MatchesExit swapScan 0 := by
  intro a edge hit
  cases a <;> cases hit <;> decide

example : ValidSchedule machine.interferes (exitPub.placeBlock exitUnique 0 loopShape) :=
  Assignment.placeBlock_validSchedule machineLaws exitLayout (by decide) swapPacked
    exitValid exitDone 0 loopShape loopExit

-- Both arms reach the same block. The true arm exchanges the parameters.
-- On the false arm the two swaps cancel and the incoming state suffices.
private def loweredLoop := materialize (exitPub.placeBlock exitUnique 0 loopShape)

example (i j : Nat) {before : AnyStorage target → Nat}
    (agree : exitSwap.Agrees layout (loopValues i j) before (Run.availableBefore 6)) :
    (∃ cs, loweredLoop.atPosition (.edge .trueEdge) = some cs ∧ cs ≠ [] ∧
      exitSwap.Agrees layout (loopValues j i) (execute before (ofCopies scratch cs))
        (Run.availableBefore 2)) ∧
    loweredLoop.atPosition (.edge .falseEdge) = some [] ∧
    exitSwap.Agrees layout (loopValues i j) before (Run.availableBefore 2) := by
  obtain ⟨cs, found, swapped⟩ := Assignment.materialized_successor_entry_agreement
    machineLaws exitLayout (by decide) swapPacked exitValid exitDone 0 loopShape loopExit
    .trueEdge (edge := ⟨⟨0⟩, ⟨0⟩⟩) rfl swapEntry (swapValues i j) agree
  obtain ⟨other, hit, kept⟩ := Assignment.materialized_successor_entry_agreement
    machineLaws exitLayout (by decide) swapPacked exitValid exitDone 0 loopShape loopExit
    .falseEdge (edge := ⟨⟨0⟩, ⟨1⟩⟩) rfl keepEntry (keepValues i j) agree
  change some (lowerSequence (arm ⟨1⟩)) = some other at hit
  have empty : other = [] := by
    rw [← Option.some.inj hit, lowerSequence, resolve]
    change resolvePending (T := target) [] = []
    rw [resolvePending]
    rfl
  subst other
  have nonempty : cs ≠ [] := by
    intro eq
    change some (lowerSequence (arm ⟨0⟩)) = some cs at found
    have impossible := (Option.some.inj found).trans eq
    rw [lowerSequence, resolve, resolvePending] at impossible
    split at impossible
    · contradiction
    · contradiction
  exact ⟨⟨cs, found, nonempty, swapped⟩, hit, kept⟩

example {σ : Typing target}
    (agree : exitSwap.Agrees layout expectedType σ (Run.availableBefore 6)) :
    ∃ cs, loweredLoop.atPosition (.edge .trueEdge) = some cs ∧
      exitSwap.Agrees layout expectedType (execute σ (ofCopies scratch cs))
        (Run.availableBefore 2) :=
  Assignment.materialized_successor_entry_agreement machineLaws exitLayout (by decide)
    swapPacked exitValid exitDone 0 loopShape loopExit .trueEdge (edge := ⟨⟨0⟩, ⟨0⟩⟩)
    rfl swapEntry (swapScan.edge_types_agree ⟨0⟩) agree

private theorem loopAligned : ∀ (i : Nat) (b : BlockShape), [loopShape][i]? = some b →
    b.MatchesExit swapScan (([loopShape].take i).map BlockShape.width).sum := by
  intro i b hit
  cases i with
  | zero => cases hit; exact loopExit
  | succ i => simp at hit

-- Both arms target the same successor. Only the edge IDs must differ.
private theorem loopIds : BlockShape.UniqueEdgeIds [loopShape] := by
  rintro e i arm j other ⟨b, x, hi, hx, rfl⟩ ⟨c, y, hj, hy, eq⟩
  cases i <;> cases j <;> simp at hi hj
  subst b c
  cases arm <;> cases other <;> cases hx <;> cases hy <;> cases eq <;> exact ⟨rfl, rfl⟩

private theorem loopPresent {scan : LiveRangeScan target}
    (ids : ∀ b ∈ scan.edgeBindings, b.edge = ⟨0⟩ ∨ b.edge = ⟨1⟩) :
    scan.EdgesPresent [loopShape] := by
  intro b hb
  rcases ids b hb with left | right
  · exact ⟨0, .trueEdge, loopShape, ⟨⟨0⟩, ⟨0⟩⟩, rfl, rfl, left.symm⟩
  · exact ⟨0, .falseEdge, loopShape, ⟨⟨0⟩, ⟨1⟩⟩, rfl, rfl, right.symm⟩

example : ∀ e moves, (e, moves) ∈ exitPub.edges →
    ∃ binding ∈ swapScan.edgeBindings, binding.edge = e ∧
      exitPub.EdgeAttached exitUnique [loopShape] binding ∧
      (exitPub.edgeSequence exitUnique e).map ParallelTransfer.assignments = [moves] :=
  Assignment.published_edge_placed machineLaws exitLayout (by decide)
    swapPacked exitValid exitDone loopIds (loopPresent (by decide)) loopAligned

example : ¬ BlockShape.UniqueEdgeIds [loopShape, loopShape] := by
  intro unique
  have bad := @unique ⟨0⟩ 0 .trueEdge 1 .trueEdge
    ⟨loopShape, ⟨⟨0⟩, ⟨0⟩⟩, rfl, rfl, rfl⟩ ⟨loopShape, ⟨⟨0⟩, ⟨0⟩⟩, rfl, rfl, rfl⟩
  cases bad.1

example : ¬ swapScan.EdgesPresent [terminalShape] := by
  intro present
  obtain ⟨i, arm, b, edge, found, hit, _⟩ := present
    ⟨⟨0⟩, (argument 0).anchor, second.anchor, 6, 1⟩ List.mem_cons_self
  cases i <;> simp at found
  subst b
  cases arm <;> contradiction

-- The exit swap cancels on only one arm. Both arms retain their effects.
example :
    let placed := exitPub.placeBlock exitUnique 0 loopShape
    Block.map effect (Block.map ofSchedule (schedule placed)) =
      Block.map effect (Block.map (ofCopies scratch) (materialize placed)) := by
  have sound := Assignment.materialize_sound machineLaws exitLayout (by decide)
    swapPacked exitValid exitDone [loopShape] loopAligned
  exact (sound _ List.mem_cons_self).effects

-- The same scan permits other placements. Use the actual strategy result
-- for frame layout, agreement with the scan and the block being lowered.
example {w : Weight target} (strategy : Strategy machine w (pack swapScan []))
    (laws : FrameLayoutLaws machine (strategy.run machineLaws).assignment layout) :
    let r := strategy.run machineLaws
    let complete := allocation_complete machineLaws (by decide)
      (scan := swapScan) (by decide) [] strategy
    let valid := complete.2.1
    let done := complete.2.2.1
    let pub := r.assignment.publish layout (by decide) swapPacked valid.1 done
    let h := Assignment.publish_unique machineLaws laws (by decide) swapPacked valid.1 valid.2.2 done
    let placed := pub.placeBlock h 0 loopShape
    pub.AgreesWithScan machine swapScan ∧
    Block.Refines (Block.map ofSchedule (schedule placed))
      (Block.map (ofCopies scratch) (materialize placed)) := by
  obtain ⟨_, _, _, _, _, agrees⟩ := allocation_correct machineLaws
    (scan := swapScan) (by decide) (by decide) [] strategy laws
  obtain ⟨_, _, _, _, sound⟩ := allocation_materialize_sound machineLaws
    (scan := swapScan) (by decide) (by decide) [] strategy laws [loopShape] loopAligned
  exact ⟨agrees, sound _ List.mem_cons_self⟩

example : ¬ loopShape.MatchesExit swapScan 2 := by
  intro aligned
  have wrong := aligned .trueEdge _ rfl
    ⟨⟨0⟩, (argument 0).anchor, second.anchor, 6, 1⟩ List.mem_cons_self rfl
  contradiction

example :
    let block := schedule (exitPub.placeBlock exitUnique 0 loopShape)
    block.atPosition (.edge .trueEdge) = some (arm ⟨0⟩) ∧
    block.atPosition (.edge .falseEdge) = some (arm ⟨1⟩) ∧
    block.atPosition (.edge .unconditional) = none := ⟨rfl, rfl, rfl⟩

-- An empty body places the first moves before its terminator at 2.
-- The next block begins at 6, so its first body instruction reads row 8.
private def consecutive : Publication target :=
  { fanPub with splits := fanPub.splits ++ [(8, (keepPub.splits.lookup 2).getD [])] }

private theorem consecutiveUnique : consecutive.UniqueDestinations := by
  constructor <;> decide

#guard (consecutive.splitSequence consecutiveUnique 2).map (·.assignments.length) == [2] &&
  (consecutive.splitSequence consecutiveUnique 8).map (·.assignments.length) == [1]

example :
    let first : BlockShape := ⟨[], .unconditionalBranch ⟨7⟩ ⟨⟨1⟩, ⟨3⟩⟩⟩
    let last : BlockShape := ⟨[⟨8⟩], .terminal ⟨9⟩⟩
    let blocks := consecutive.placeBlocks consecutiveUnique [first, last]
    let a := schedule blocks[0]
    let b := schedule blocks[1]
    a.atPosition (.body 0) = none ∧
    a.atPosition .beforeTerminator = some (consecutive.splitSequence consecutiveUnique 2) ∧
    a.atPosition (.edge .unconditional) = some [] ∧
    b.atPosition (.body 0) = some (consecutive.splitSequence consecutiveUnique 8) ∧
    b.atPosition .beforeTerminator = some [] ∧
    b.atPosition (.edge .unconditional) = none := by
  exact ⟨rfl, rfl, rfl, rfl, rfl, rfl⟩

-- Both arms pass x2 twice. Bindings for the arms are interleaved,
-- and arm 0 visits the two parameters in reverse bundle order.
private def repeatedScan : LiveRangeScan target :=
  ⟨[range [param], range [second],
    range [result, argument 0, argument 0 1, argument 1, argument 1 1]],
    [.blockEdge ⟨0⟩ (argument 0).anchor second.anchor, edge 1, edge 0 1,
     .blockEdge ⟨1⟩ (argument 1 1).anchor second.anchor]⟩

example : repeatedScan.EdgesPresent [loopShape] := loopPresent (by decide)

private def repeatedWith (source : Fin 8) : Assignment (pack repeatedScan []) where
  slices i :=
    let loc : Location target (pack repeatedScan [])[i].allocationType :=
      .physical (.reg ⟨if i.val == 2 then source else ⟨i.val, by
        have h := i.isLt; change i.val < 3 at h; omega⟩⟩)
    [{ Slice.whole (pack repeatedScan [])[i] with location := some loc }]

private def repeatedArgs := repeatedWith 2
example : repeatedArgs.Valid machine := by decide
private def repeatedPub := repeatedArgs.publish layout (scan := repeatedScan) (a := machine)
  (by decide) (pack_correct machine repeatedScan (by decide) []) (by decide) (by decide)

#guard copies repeatedPub.edges ==
  [(⟨0⟩, [(x 1, x 2), (x 0, x 2)]), (⟨1⟩, [(x 0, x 2), (x 1, x 2)])]

private theorem repeatedUnique : repeatedPub.UniqueDestinations := by constructor <;> decide
#guard (repeatedPub.edgeSequence repeatedUnique ⟨1⟩).map
  (fun phase => phase.assignments.map (·.dst.storage)) == [[x 0, x 1]]
#guard (repeatedPub.edgeSequence repeatedUnique ⟨2⟩).isEmpty

-- Both parameters now receive x0. The identity still owns destination x0
-- on each arm, whether it appears before or after the copy to x1.
private def sharedArg := repeatedWith 0
example : sharedArg.Valid machine := by decide
private def sharedPub := sharedArg.publish layout (scan := repeatedScan) (a := machine)
  (by decide) (pack_correct machine repeatedScan (by decide) []) (by decide) (by decide)
private theorem sharedUnique : sharedPub.UniqueDestinations := by constructor <;> decide

#guard copies sharedPub.edges == [(⟨0⟩, [(x 1, x 0)]), (⟨1⟩, [(x 1, x 0)])]
example : (repeatedScan.connections.filterMap (Publication.edgeTransfer sharedPub.occurrences)).map
    Publication.destinationKey = [(⟨0⟩, x 1), (⟨1⟩, x 0), (⟨0⟩, x 0), (⟨1⟩, x 1)] := by decide

example {V : Type} (before : AnyStorage target → V) :
    let after := execute before (ofSchedule (sharedPub.edgeSequence sharedUnique ⟨0⟩))
    after (.program (x 0)) = before (.program (x 0)) ∧
    after (.program (x 1)) = before (.program (x 0)) := by
  intro after
  constructor <;> rfl

-- Reusing the parameter on one arm instead violates the scan contract.
example : ¬ WellFormed machine { repeatedScan with connections := [edge 0, edge 0 1] } :=
  by decide

-- A forwarded guard gets an operand entry. Its result needs no anchor.
private def ret : Occ := { input with position := 4, anchor := .operand ⟨2⟩ 0 }
private def guardScan : LiveRangeScan target := ⟨[range [param, input, ret]], []⟩
private def guardSlices := single [param, input, ret]
  [part 0 1 none (reg 0), part 1 2 (some 2) (reg 1), part 2 3 (some 4) (reg 0)]
example : guardSlices.Valid machine := by decide
private def guardPub := guardSlices.publish layout (scan := guardScan) (a := machine)
  (by decide) (pack_correct machine guardScan (by decide) []) (by decide) (by decide)
#guard copies guardPub.splits == [(2, [(x 1, x 0)]), (4, [(x 0, x 1)])]
#guard (guardPub.occurrences.lookup input.anchor).any (fun l => l.snd.storage == x 1) &&
  (guardPub.occurrences.lookup ret.anchor).any (fun l => l.snd.storage == x 0) &&
  (guardPub.occurrences.lookup result.anchor).isNone

-- The two bundles transfer at the same boundary. The destructive
-- connection contributes no edge move, even with different locations.
private def twoScan : LiveRangeScan target :=
  ⟨[range [param, input], range [second, repeated], range [result]],
    [.sameAsInput input.anchor result.anchor]⟩

private def twoWith (left right : Fin 8) : Assignment (pack twoScan []) where
  slices i := by
    match i with
    | ⟨0, _⟩ => exact [part 0 1 none (reg 0), part 1 2 (some 2) (reg left)]
    | ⟨1, _⟩ => exact [part 0 1 none (reg 1), part 1 2 (some 2) (reg right)]
    | ⟨2, _⟩ => exact [part 0 1 none (reg 2)]
    | ⟨n+3, h⟩ => exact False.elim (by change n + 3 < 3 at h; omega)

-- The two incoming runs have identical endpoints in different bundles.
-- Only the second receipt needs a move. The first keeps x0.
private def mixed := twoWith 0 3
example : mixed.Valid machine := by decide
private def mixedPub := mixed.publish layout (scan := twoScan) (a := machine)
  (by decide) (pack_correct machine twoScan (by decide) []) (by decide) (by decide)
private theorem mixedUnique : mixedPub.UniqueDestinations := by constructor <;> decide
#guard copies mixedPub.splits == [(2, [(x 3, x 1)])]
example : splitEffect mixedPub mixedUnique 2 (x 0) = .program (x 0) ∧
    splitEffect mixedPub mixedUnique 2 (x 3) = .program (x 1) := by decide

private def two := twoWith 1 0
example : two.Valid machine := by decide
private def twoPub := two.publish layout (scan := twoScan) (a := machine)
  (by decide) (pack_correct machine twoScan (by decide) []) (by decide) (by decide)
#guard copies twoPub.splits == [(2, [(x 1, x 0), (x 0, x 1)])] && twoPub.edges.isEmpty

private theorem twoUnique : twoPub.UniqueDestinations := by constructor <;> decide
example : splitEffect twoPub twoUnique 2 (x 0) = .program (x 1) ∧
    splitEffect twoPub twoUnique 2 (x 1) = .program (x 0) := by decide

-- Both sides of a swap must read the pre-transfer values.
example (a b : Nat) :
    let physical : AnyStorage target → Nat := fun d => if d = .program (x 0) then a else b
    let after := execute physical (ofSchedule (twoPub.splitSequence twoUnique 2))
    after (.program (x 0)) = b ∧ after (.program (x 1)) = a := by
  exact ⟨rfl, rfl⟩

-- The two parameter definitions at position 1 write their own values.
example {V : Type} (values : OccurrenceAnchor → V) (before : AnyStorage target → V) :
    ∃ after, two.DefinitionsApplied layout 1 (fun _ => values) before after ∧
      after (.program (x 0)) = values param.anchor ∧
      after (.program (x 1)) = values second.anchor ∧
      ∀ d, after (.scratch d) = before (.scratch d) := by
  have applied := Assignment.published_definitionsApplied (s := two) (frame := layout)
    (by decide) (pack_correct machine twoScan (by decide) []) (by decide) (by decide)
    (by decide) 1 (fun _ => values) before
  exact ⟨_, applied, applied.writes (i := ⟨0, by decide⟩) (r := ⟨.definition param.anchor 1, 2⟩) (by decide) rfl,
    applied.writes (i := ⟨1, by decide⟩) (r := ⟨.definition second.anchor 1, 2⟩) (by decide) rfl,
    fun d => applied.preserves (.scratch d) (fun _ _ _ eq => nomatch eq)⟩

-- Position 2 contains the swap receipts. Applying definitions preserves
-- the whole post-transfer state, including both sides of the swap.
example {V : Type} {values : OccurrenceAnchor → V} {transferred after : AnyStorage target → V}
    (applied : two.DefinitionsApplied layout 2 (fun _ => values) transferred after) :
    after = transferred := by
  have origins : two.assignedOrigins layout =
      [(.definition param.anchor 1, x 0), (.incoming 2, x 1),
       (.definition second.anchor 1, x 1), (.incoming 2, x 0),
       (.definition result.anchor 3, x 2)] := rfl
  apply applied.unique
  constructor
  · intro i r d k mem org
    have hit := Assignment.mem_assignedOrigins_iff.mpr ⟨i, r, mem, org⟩
    simp [origins] at hit
  · exact fun _ _ => rfl

-- A split between touching slices in the same spill slot leaves no phase.
private def sameSlot := single [param, argument 0]
  [part 0 1 none (.spill ⟨8, 0⟩), part 1 2 (some 6) (.spill ⟨8, 0⟩)]
example : sameSlot.Valid machine := by decide
private def samePub := sameSlot.publish layout (scan := gapScan) (a := machine)
  (by decide) (pack_correct machine gapScan (by decide) []) (by decide) (by decide)
#guard samePub.splits.isEmpty && samePub.edges.isEmpty

-- A spilled definition supplies both a register use and a fixed use.
private def requirementsScan : LiveRangeScan target :=
  ⟨[range [param, input, fixed repeated 2]], []⟩
private def requirementsAssignment := single [param, input, fixed repeated 2]
  [part 0 1 none (.spill ⟨8, 0⟩), part 1 2 (some 2) (reg 0), part 2 3 (some 2) (reg 2)]
private def requirementsPub := requirementsAssignment.publish layout (a := machine)
  (scan := requirementsScan) (by decide) (pack_correct machine requirementsScan (by decide) [])
  (by decide) (by decide)

example : requirementsPub.LocationsLegal machine requirementsScan :=
  Assignment.published_locations_legal (s := requirementsAssignment) (by decide)
    (pack_correct machine requirementsScan (by decide) []) (by decide) (by decide) (by decide) layout

-- A different allocatable register still violates the fixed use.
example : ¬ requirementsPub.LocationsLegal machine
    ⟨[range [param, input, fixed repeated 1]], []⟩ := by
  intro legal
  obtain ⟨loc, hit, accepted⟩ := legal _ List.mem_cons_self (fixed repeated 1)
    (.tail _ (.tail _ List.mem_cons_self))
  change some (⟨.gpr64, (reg 2).project layout⟩ : PhysicalLocation target) = some ⟨.gpr64, loc⟩ at hit
  cases Option.some.inj hit
  contradiction

end CloverJIT.Allocation.Examples
