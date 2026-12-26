import CloverJIT.Assembly
import CloverJIT.SparseOrigins
import CloverJIT.DifferentialFormat

namespace CloverJIT.MaterializerDifferential

open Lean (Json)
open AArch64 DifferentialFormat

structure Fixture where
  blocks : List (BlockId × AllocatedBlock target)

def Fixture.lookup (fixture : Fixture) : AllocatedCFG target :=
  fun id => (fixture.blocks.find? fun b => decide (b.1 = id)).map Prod.snd

private structure ScratchPair where
  saved : Nat
  temporary : Nat

private structure Config where
  scratch : RegisterClass → ScratchPair
  byteOffsets : Array Int

private def decodeScratch (j : Json) : Decode ScratchPair := do
  fields j ["saved", "temporary"]
  let saved ← natField j "saved"
  let temporary ← natField j "temporary"
  unless saved < 64 && temporary < 64 && saved != temporary do
    throw "expected two distinct scratch registers in 0..63"
  return ⟨saved, temporary⟩

private def decodeConfig (j : Json) : Decode Config := do
  let scratch ← j.getObjVal? "scratch"
  fields scratch ["gpr", "simd"]
  let gpr ← decodeScratch (← scratch.getObjVal? "gpr")
  let simd ← decodeScratch (← scratch.getObjVal? "simd")
  let slots ← (← j.getObjVal? "stack_slots").getArr?
  let mut bindings := []
  let mut byteOffsets := #[]
  for slot in slots do
    fields slot ["kind", "byte_offset"]
    let kind ← (← slot.getObjVal? "kind").getStr?
    unless ["incoming_parameter", "local_or_temporary", "outgoing_call_argument", "spill_slot"].contains kind do
      throw s!"unknown stack kind '{kind}'"
    let offset ← (← slot.getObjVal? "byte_offset").getInt?
    unless -2147483648 ≤ offset && offset ≤ 2147483647 do throw "stack offset outside int32"
    if bindings.contains (kind, offset) then throw s!"duplicate stack slot ({kind}, {offset})"
    bindings := (kind, offset) :: bindings
    byteOffsets := byteOffsets.push offset
  return ⟨(fun | .gpr => gpr | .simd => simd), byteOffsets⟩

private def location (cfg : Config) (ty : AllocationType) (s : String) :
    Decode (ProgramLocation target ty) := do
  let loc ← DifferentialFormat.location (fun n => cfg.byteOffsets[n]?) ty s
  if let .reg r := loc then
    let pair := cfg.scratch ty.registerClass
    if r.val == pair.saved || r.val == pair.temporary then throw s!"reserved scratch register '{s}'"
  return loc

private def decodeTransfer (cfg : Config) (j : Json) : Decode (Transfer target) := do
  let #[.str dst, .str src] ← j.getArr? | throw "expected [destination, source]"
  let types : List AllocationType := [.gpr32Raw, .gpr64Raw, .gpr64Tagged, .simd64, .simd128]
  let some ty := types.find? (fun t => dst.startsWith (typeLetter t))
    | throw s!"unknown allocation type in '{dst}'"
  return ⟨ty, ← location cfg ty dst, ← location cfg ty src⟩

private def decodePhase (cfg : Config) (j : Json) : Decode (ParallelTransfer target) := do
  let writes ← (← j.getArr?).toList.mapM (decodeTransfer cfg)
  if h : (writes.map (·.dst.storage)).Nodup then return ⟨writes, h⟩
  else throw "duplicate destination within a phase"

private def sequenceField (cfg : Config) (j : Json) (name : String) : Decode (Sequence target) := do
  (← (← j.getObjVal? name).getArr?).toList.mapM (decodePhase cfg)
    |>.mapError fun e => s!"{name}: {e}"

private def decodeEdge (cfg : Config) (j : Json) : Decode (Edge (Sequence target)) := do
  return ⟨⟨← idField j "target"⟩, ← sequenceField cfg j "transfers"⟩

private def decodeTerminator (cfg : Config) (j : Json) : Decode (AllocatedTerminator target) := do
  let common := ["kind", "id", "before"]
  let id : InstructionId := ⟨← idField j "id"⟩
  match ← (← j.getObjVal? "kind").getStr? with
  | "terminal" =>
    fields j common
    return .terminal id
  | "unconditional_branch" =>
    fields j (common ++ ["exit", "target", "transfers"])
    return .unconditionalBranch id (← sequenceField cfg j "exit") (← decodeEdge cfg j)
  | "conditional_branch" =>
    fields j (common ++ ["exit", "true", "false"])
    let arm := fun name => do
      let edge ← j.getObjVal? name
      fields edge ["target", "transfers"]
      decodeEdge cfg edge
    return .conditionalBranch id (← sequenceField cfg j "exit") (← arm "true") (← arm "false")
  | kind => throw s!"unknown terminator '{kind}'"

private def decodeBlock (cfg : Config) (j : Json) : Decode (BlockId × AllocatedBlock target) := do
  fields j ["id", "entry", "body", "terminator"]
  let id : BlockId := ⟨← idField j "id"⟩
  let entry ← sequenceField cfg j "entry"
  let body ← (← (← j.getObjVal? "body").getArr?).toList.mapM fun i => do
    fields i ["id", "before"]
    return Instruction.mk ⟨← idField i "id"⟩ (← sequenceField cfg i "before")
  let term ← j.getObjVal? "terminator"
  return (id, ⟨entry, body, ← sequenceField cfg term "before", ← decodeTerminator cfg term⟩)

private def validateSequence (s : Sequence target) : Decode Unit := do
  let mut slots := []
  for phase in s do
    for a in phase.assignments do
      for loc in [a.dst.storage, a.src.storage] do
        if let .stack .. := loc then
          if slots.any (partialOverlap loc) then throw "partially overlapping stack accesses"
          slots := loc :: slots
  unless (SparseState.summarize (ofSchedule s)).isSome do
    throw "inconsistent allocation types in sequence"

private def validate (fixture : Fixture) : Decode Unit := do
  unless (fixture.blocks.map Prod.fst).Nodup do throw "duplicate block ID"
  let mut ids := []
  for (_, block) in fixture.blocks do
    -- Check the same uninterrupted sequences that the materializer lowers.
    let b := schedule block
    for i in b.body do
      validateSequence i.before
      ids := i.id :: ids
    validateSequence b.beforeTerminator
    let termId := match b.terminator with
      | .terminal id | .unconditionalBranch id _ | .conditionalBranch id _ _ => id
    ids := termId :: ids
    for arm in [Arm.unconditional, .trueEdge, .falseEdge] do
      if let some edge := b.terminator.atArm arm then
        unless (fixture.lookup edge.target).isSome do throw s!"unknown target {edge.target.index}"
        validateSequence edge.moves
  unless ids.Nodup do throw "duplicate instruction ID"

def decodeFixture (j : Json) : Except String Fixture := do
  fields j ["version", "scratch", "stack_slots", "blocks"]
  unless (← natField j "version") == 3 do throw "unsupported version"
  let cfg ← decodeConfig j
  let blocks ← (← j.getObjVal? "blocks").getArr?
  if blocks.isEmpty then throw "expected at least one block"
  let fixture := Fixture.mk (← blocks.toList.mapM (decodeBlock cfg))
  validate fixture
  return fixture

end CloverJIT.MaterializerDifferential
