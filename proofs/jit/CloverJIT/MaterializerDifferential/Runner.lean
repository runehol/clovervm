import CloverJIT.MaterializerDifferential.Format
import Lean.Data.Json

namespace CloverJIT.MaterializerDifferential

open Lean (Json toJson)

private def blockId : EmissionBlockId → Json
  | .original id => toJson id.index
  | .helper id arm =>
    let name := match arm with
      | .unconditional => "unconditional"
      | .trueEdge => "true"
      | .falseEdge => "false"
    .arr #[toJson id.index, .str name]

private def reg {cls : RegisterClass} (r : AnyRegister cls) : Json :=
  .str (classLetter cls ++ match r with
    | .inl n => toString n.index
    | .inr .saved => "saved"
    | .inr .temporary => "temporary")

private def stack {cls : RegisterClass} (slot : StackSlot cls) : Json :=
  .str s!"{classLetter cls}stack{slot.index}"

private def copy {cls : RegisterClass} : InsertedCopy cls → Json
  | .mov dst src => .arr #[.str "mov", reg dst, reg src]
  | .loadStack dst src => .arr #[.str "load", reg dst, stack src]
  | .storeStack dst src => .arr #[.str "store", stack dst, reg src]

private def copies (ops : Copies) : List Json :=
  (ops .gpr).map copy ++ (ops .simd).map copy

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

private def original (id : BlockId) (b : Block Copies EmissionBlockId) : Json :=
  let body := b.body.flatMap fun i =>
    copies i.before ++ [Json.arr #[.str "original", toJson i.id.index]]
  block (.original id) (body ++ copies b.beforeTerminator) (terminator b.terminator)

private def helper (id : BlockId) (arm : Arm) (b : HelperBlock) : Json :=
  block (.helper id arm) (copies b.copies)
    (Json.mkObj [("kind", .str "unconditional_branch"), ("target", toJson b.target.index)])

def run (fixture : Fixture) : Json := Id.run do
  let cfg := transformCFG fixture.lookup
  let mut originals := #[]
  let mut helpers := #[]
  for (id, _) in fixture.blocks do
    if let some b := lookupOriginal cfg id then
      originals := originals.push (original id b)
    for arm in [Arm.unconditional, .trueEdge, .falseEdge] do
      if let some b := lookupHelper cfg id arm then
        helpers := helpers.push (helper id arm b)
  return Json.mkObj [("blocks", .arr (originals ++ helpers))]

end CloverJIT.MaterializerDifferential
