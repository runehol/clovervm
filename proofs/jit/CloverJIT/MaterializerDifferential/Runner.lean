import CloverJIT.MaterializerDifferential.Format
import Lean.Data.Json

namespace CloverJIT.MaterializerDifferential

open Lean (Json toJson)
open AArch64

private def blockId : EmissionBlockId → Json
  | .original id => toJson id.index
  | .helper id arm =>
    let name := match arm with
      | .unconditional => "unconditional"
      | .trueEdge => "true"
      | .falseEdge => "false"
    .arr #[toJson id.index, .str name]

private def reg {ty : AllocationType} (r : RegisterAccess target ty) : Json :=
  .str (typeLetter ty ++ match r with
    | .program n => toString n.val
    | .saved => "saved"
    | .temporary => "temporary")

private def stack {ty : AllocationType} (slot : StackAccess ty) : Json :=
  .str s!"{typeLetter ty}stack{slot.index}"

private def copy : InsertedCopy target → Json
  | .mov dst src => .arr #[.str "mov", reg dst, reg src]
  | .loadStack dst src => .arr #[.str "load", reg dst, stack src]
  | .storeStack dst src => .arr #[.str "store", stack dst, reg src]

private def copies (ops : Copies target) : List Json :=
  ops.map copy

private def terminator : Terminator EmissionBlockId → Json
  | .terminal id => Json.mkObj [("kind", .str "terminal"), ("id", toJson id.index)]
  | .unconditionalBranch id edge =>
    Json.mkObj [("kind", .str "unconditional_branch"), ("id", toJson id.index),
                ("target", blockId edge)]
  | .conditionalBranch id t f =>
    Json.mkObj [("kind", .str "conditional_branch"), ("id", toJson id.index),
                ("true", blockId t), ("false", blockId f)]

private def block (id : EmissionBlockId) (body : List Json) (term : Json) : Json :=
  Json.mkObj [("id", blockId id), ("body", .arr body.toArray), ("terminator", term)]

private def original (id : BlockId) (b : Block (Copies target) EmissionBlockId) : Json :=
  let body := b.body.flatMap fun i =>
    copies i.before ++ [Json.arr #[.str "original", toJson i.id.index]]
  block (.original id) (body ++ copies b.beforeTerminator) (terminator b.terminator)

private def helper (id : BlockId) (arm : Arm) (b : HelperBlock target) : Json :=
  block (.helper id arm) (copies b.copies)
    (Json.mkObj [("kind", .str "unconditional_branch"), ("target", toJson b.target.index)])

def run (fixture : Fixture) : Json := Id.run do
  let mut originals := #[]
  let mut helpers := #[]
  for (id, input) in fixture.blocks do
    let assembled := assembleBlock (materialize input)
    originals := originals.push (original id (projectOriginal id assembled))
    for arm in [Arm.unconditional, .trueEdge, .falseEdge] do
      if let some b := projectHelper arm assembled then
        helpers := helpers.push (helper id arm b)
  return Json.mkObj [("blocks", .arr (originals ++ helpers))]

end CloverJIT.MaterializerDifferential
