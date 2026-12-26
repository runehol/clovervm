import CloverJIT.AllocationDifferential.Cost
import CloverJIT.AllocationDifferential.Format
import CloverJIT.AllocationDifferential.Requirements
import CloverJIT.AllocationDifferential.FrameLayout
import CloverJIT.Allocation.Correctness
import CloverJIT.Allocation.ReferenceStrategyProofs
import Lean.Data.Json

namespace CloverJIT.AllocationDifferential

open Lean (Json toJson)
open AArch64 Allocation MaterializerDifferential

private def typeName : AllocationType → String
  | .gpr32Raw => "gpr32_raw"
  | .gpr64Raw => "gpr64_raw"
  | .gpr64Tagged => "gpr64_tagged"
  | .simd64 => "simd64"
  | .simd128 => "simd128"

private def anchor : OccurrenceAnchor → Json
  | .operand id i => .arr #[.str "operand", toJson id.index, toJson i]
  | .result id => .arr #[.str "result", toJson id.index]
  | .temporary id i => .arr #[.str "temporary", toJson id.index, toJson i]
  | .clobber id i => .arr #[.str "clobber", toJson id.index, toJson i]
  | .edgeArgument e i => .arr #[.str "edge_argument", toJson e.index, toJson i]

private def bundle (b : Bundle target) : Json :=
  Json.mkObj [("type", .str (typeName b.allocationType)),
    ("anchors", toJson (b.occurrences.map fun o => anchor o.anchor))]

variable {t : AllocationType}

private def physical : ProgramLocation target t → Json
  | .reg r => .str s!"{typeLetter t}{r.val}"
  | .stack s => .str s!"{typeLetter t}stack{s.index}"

private def location : Location target t → Json
  | .physical p => physical p
  | .spill id => Json.mkObj [("spill", toJson id.index), ("size", toJson id.size)]

private def requirement : LocationRequirement target t → Json
  | .anyLocation _ => .str "any_location"
  | .anyRegister => .str "any_register"
  | .fixedLocation p => physical p

def inspectSlice (p : Problem) (os : List (Occurrence target t))
    (x : Slice target t) (out : Option Allocation.Position) : Json :=
  let priority := x.priority p.weight os out
  let (summary, conflict) := match summarize (machine p.config) x.beginIdx (x.selected os) with
    | .ok r => (requirement r, Json.null)
    | .error i => (Json.str "incompatible", toJson i)
  let coverage := (x.coverage os out).map fun i => Json.arr #[toJson i.start, toJson i.stop]
  Json.mkObj [("begin", toJson x.beginIdx), ("end", toJson x.endIdx),
    ("incoming", toJson x.incoming), ("outgoing", toJson out),
    ("coverage", toJson coverage), ("requirement", summary), ("first_incompatible", conflict),
    ("splittable", toJson (x.splittable os out)), ("rank", toJson priority.rank),
    ("weight", toJson priority.weight), ("location", toJson (x.location.map location))]

/-- The outer index follows first-anchor order. The inner index is the
    current slice index and can change when a slice splits. -/
def inspectAssignment (p : Problem) {bs : Array (Bundle target)} (s : Assignment bs) : Json :=
  toJson ((List.finRange bs.size).map fun i =>
    (Slice.withOutgoing (s.slices i)).map fun (x, out) =>
      inspectSlice p bs[i].occurrences x out)

private def selection (bs : Array (Bundle target)) (sl : SliceId bs.size) :=
  [("bundle", toJson ((firstAnchor bs[sl.bundle]).map anchor)), ("slice", toJson sl.index)]

private def action {bs : Array (Bundle target)} (r : StepRecord bs) : Json :=
  let id := selection bs r.selected
  match r.action with
  | .place loc => Json.mkObj [("place", Json.mkObj (id ++ [("location", location loc)]))]
  | .split cut => Json.mkObj [("split", Json.mkObj (id ++
      [("index", toJson cut.index), ("transfer", toJson cut.transfer)]))]

def decodeActions (p : Problem) (bs : Array (Bundle target)) (actions : Array Json) :
    Except String (Array (StepRecord bs)) := do
  -- Reserve room in the C++ signed frame for one aligned spill per action.
  let boundary := p.config.fixedCells.foldl (fun b c => min b c.byteOffset) (0 : Int)
  unless boundary - 32 * (actions.size : Int) ≥ -(2^31 : Int) do
    throw "insufficient spill space for fixture actions"
  let mut records := #[]
  for j in actions do
    let r ← (decodeAction p.config bs j).mapError fun e => s!"actions[{records.size}]: {e}"
    records := records.push r
  return records

private def moves (xs : List (Transfer target)) : Json :=
  toJson (xs.map fun m => Json.arr #[physical m.dst, physical m.src])

/-- Only serialize publications covered by the agreement theorem. -/
private def publication (p : Problem) (pub : Publication target)
    (_ : pub.AgreesWithScan (machine p.config) p.scan) : Json :=
  let occurrences := pub.occurrences.map fun (key, loc) =>
    Json.arr #[anchor key, physical loc.2]
  let splits := pub.splits.map fun (pos, xs) =>
    Json.mkObj [("position", toJson pos), ("moves", moves xs)]
  let edges := pub.edges.map fun (edge, xs) =>
    Json.mkObj [("edge", toJson edge.index), ("moves", moves xs)]
  Json.mkObj [("occurrences", toJson occurrences), ("splits", toJson splits), ("edges", toJson edges)]

private def publishChecked (p : Problem) {bs : Array (Bundle target)}
    (packed : PackingCorrect (machine p.config) p.scan bs)
    (s : Assignment bs) (valid : s.Valid (machine p.config)) (done : s.Complete)
    (supported : EightByteSpills s) :
    {pub : Publication target // pub.AgreesWithScan (machine p.config) p.scan} :=
  ⟨s.publish (frameLayout p.config) p.wellFormed packed valid.1 done,
    Assignment.publish_agrees_with_scan (targetLaws p.valid)
      (frameLayoutLaws valid.2.1 supported) p.wellFormed packed valid done⟩

/-- Only used spills need a representable signed byte displacement.
    The fixture layout places them at or above zero. -/
private def reportPublication (p : Problem) {bs : Array (Bundle target)}
    (s : Assignment bs) (pub : Publication target)
    (agrees : pub.AgreesWithScan (machine p.config) p.scan) (result : Json) : Json :=
  let base := spillBase p.config
  if s.usedSlots.any (fun id => spillOffset base id ≥ 2^31) then
    result.setObjVal! "publication_error" (.str "frame_offset_overflow")
  else result.setObjVal! "publication" (publication p pub agrees)

private def finish (p : Problem) {bs : Array (Bundle target)}
    (packed : PackingCorrect (machine p.config) p.scan bs)
    (s : Assignment bs) (valid : s.Valid (machine p.config)) (result : Json) : Json :=
  if done : s.Complete then
    if supported : EightByteSpills s then
      let pub := publishChecked p packed s valid done supported
      reportPublication p s pub.val pub.property result
    else result.setObjVal! "publication_error" (.str "unsupported_spill_width")
  else result

/-- A rejected attempt observes the unchanged assignment. Later actions
    resolve their indices against the last successful step. -/
private def runActions (p : Problem) {bs : Array (Bundle target)}
    (initial : {s : Assignment bs // s.Valid (machine p.config)})
    (actions : Array (StepRecord bs)) (observe : Bool → Assignment bs → Json) :
    {s : Assignment bs // s.Valid (machine p.config)} × Json := Id.run do
  let mut s := initial
  let mut steps := #[]
  for r in actions do
    let step := s.val.tryStep (machine p.config) p.weight r.selected r.action
    if let some accepted := step then
      s := ⟨accepted.successor, accepted.preserves_valid (targetLaws p.valid) s.property⟩
    steps := steps.push (observe step.isSome s.val)
  return (s, .arr steps)

private def scoreFields (c : CostCounts) : List (String × Json) :=
  [("score", toJson c.cost), ("counts", Json.mkObj [
    ("moves", toJson c.moves), ("loads", toJson c.loads), ("stores", toJson c.stores),
    ("fixups", toJson c.fixups), ("stack_occurrences", toJson c.stackOccurrences)])]

private def searchFields (p : Problem) {bs : Array (Bundle target)}
    (packed : PackingCorrect (machine p.config) p.scan bs)
    (width : ∀ b ∈ bs, target.width b.allocationType = 8) (limit : Nat) :
    List (String × Json) :=
  let laws := targetLaws p.valid
  let counts := publicationCounts p
  let strategy := Strategy.reference laws packed.valid p.weight
  let ref := strategy.run laws
  let reference := if done : ref.assignment.Complete then
      let valid := (strategy.run_correct laws).valid
      let pub := publishChecked p packed ref.assignment valid done
        (eightByteSpills_of_width width valid.2.1)
      Json.mkObj (scoreFields (counts pub.val pub.property.unique))
    else Json.null
  let r := search laws packed.valid p.weight (allocationScore p packed width) limit
  let stats := Json.mkObj [("limit", toJson limit), ("visited", toJson r.visited),
    ("completed", toJson r.completed), ("duplicates", toJson r.duplicates),
    ("dead_ends", toJson r.deadEnds), ("limit_reached", toJson r.limitReached)]
  let best := match r.best with
    | none => Json.null
    | some sol =>
      let pub := publishChecked p packed sol.assignment sol.valid sol.complete
        (eightByteSpills_of_width width sol.valid.2.1)
      let c := counts pub.val pub.property.unique
      let report := Json.mkObj (scoreFields c ++ [("trace", toJson (sol.trace.map action)),
        ("assignment", inspectAssignment p sol.assignment)])
      reportPublication p sol.assignment pub.val pub.property report
  [("search", stats), ("reference", reference), ("best", best)]

inductive Mode where
  | inspect
  | compact
  | reference
  | search (limit : Nat)

/-- All modes use the same packing and validate fixture actions.
    Inspection and compact comparison apply them. -/
def run (j : Json) (mode : Mode := .inspect) : Except String Json := do
  let obj ← j.getObj?
  let p ← decodeProblem (.obj (obj.erase "actions"))
  let bs := canonical (pack p.scan p.requests)
  let actions ← (obj.get? "actions").mapM fun js => do
    decodeActions p bs (← js.getArr?)
  let packed : PackingCorrect (machine p.config) p.scan bs :=
    canonical_correct (pack_correct _ _ p.wellFormed p.requests)
  let common := [("feasible", toJson p.feasible), ("bundles", toJson (bs.map bundle))]
  match mode with
  | .search limit =>
    if width : ∀ b ∈ bs, target.width b.allocationType = 8 then
      return Json.mkObj (common ++ searchFields p packed width limit)
    else throw "search requires eight-byte allocation types"
  | .inspect =>
    let initial := Assignment.initial bs
    let result := Json.mkObj (common ++ [("assignment", inspectAssignment p initial)])
    let valid := Assignment.initial_valid packed.valid
    match actions with
    | none => return finish p packed initial valid result
    | some rs =>
      let (final, steps) := runActions p ⟨initial, valid⟩ rs fun accepted s =>
        Json.mkObj [("accepted", toJson accepted), ("assignment", inspectAssignment p s)]
      return finish p packed final.val final.property (result.setObjVal! "steps" steps)
  | .compact =>
    let (final, accepted) := runActions p ⟨Assignment.initial bs, Assignment.initial_valid packed.valid⟩
      (actions.getD #[]) fun ok _ => toJson ok
    let report := Json.mkObj (common ++ [("accepted", accepted),
      ("assignment", inspectAssignment p final.val)])
    return finish p packed final.val final.property report
  | .reference =>
    let laws := targetLaws p.valid
    let strategy := Strategy.reference laws packed.valid p.weight
    let result := strategy.run laws
    let outcome := match result.outcome with
      | .complete => [("outcome", Json.str "complete")]
      | .blocked sl => [("outcome", Json.str "blocked"), ("blocked", Json.mkObj (selection bs sl))]
    let report := Json.mkObj (common ++ outcome ++ [("trace", toJson (result.trace.map action)),
      ("assignment", inspectAssignment p result.assignment)])
    return finish p packed result.assignment (strategy.run_correct laws).valid report

end CloverJIT.AllocationDifferential
