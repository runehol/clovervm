import CloverJIT.AllocationDifferential.Format
import CloverJIT.AllocationDifferential.Requirements
import Lean.Data.Json

namespace CloverJIT.AllocationDifferential

open Lean (Json toJson)
open AArch64 Allocation MaterializerDifferential

private def typeName : AllocationType → String
  | .gpr32 => "gpr32"
  | .gpr64 => "gpr64"
  | .taggedGpr64 => "tagged_gpr64"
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
  | .anyLocation => .str "any_location"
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

/-- The outer index is the immutable bundle ID. The inner index is the
    current slice index and can change when a slice splits. -/
def inspectAssignment (p : Problem) {bs : Array (Bundle target)} (s : Assignment bs) : Json :=
  toJson ((List.finRange bs.size).map fun i =>
    (Slice.withOutgoing (s.slices i)).map fun (x, out) =>
      inspectSlice p bs[i].occurrences x out)

/-- A rejected attempt observes the unchanged assignment. Later actions
    resolve their indices against the last successful step. -/
def runActions (p : Problem) {bs : Array (Bundle target)} (initial : Assignment bs)
    (actions : Array Json) : Except String Json := do
  let mut s := initial
  let mut steps := #[]
  for j in actions do
    let r ← (decodeAction p.config bs j).mapError fun e => s!"actions[{steps.size}]: {e}"
    let step := s.tryStep (machine p.config) p.weight r.selected r.action
    if let some accepted := step then
      s := accepted.successor
    steps := steps.push (Json.mkObj [("accepted", toJson step.isSome),
      ("assignment", inspectAssignment p s)])
  return .arr steps

def run (j : Json) : Except String Json := do
  let obj ← j.getObj?
  let p ← decodeProblem (.obj (obj.erase "actions"))
  let bs := pack p.scan p.requests
  let initial := Assignment.initial bs
  let result := Json.mkObj [("feasible", toJson p.feasible), ("bundles", toJson (bs.map bundle)),
    ("assignment", inspectAssignment p initial)]
  match obj.get? "actions" with
  | none => return result
  | some actions => return result.setObjVal! "steps" (← runActions p initial (← actions.getArr?))

end CloverJIT.AllocationDifferential
