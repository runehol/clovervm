import CloverJIT.Assembly
import Lean.Data.Json.Parser

namespace CloverJIT.MaterializerDifferential

open Lean (Json)

structure Fixture where
  blocks : List (BlockId × AllocatedBlock)

def Fixture.lookup (fixture : Fixture) : AllocatedCFG :=
  fun id => (fixture.blocks.find? fun b => decide (b.1 = id)).map Prod.snd

private abbrev Decode := Except String

private def fields (j : Json) (names : List String) : Decode Unit := do
  let obj ← j.getObj?
  for name in names do
    unless obj.contains name do throw s!"missing field '{name}'"
  for (name, _) in obj do
    unless names.contains name do throw s!"unexpected field '{name}'"

private def natField (j : Json) (name : String) : Decode Nat := do
  (← j.getObjVal? name).getNat? |>.mapError fun e => s!"{name}: {e}"

private def idField (j : Json) (name : String) : Decode Nat := do
  let id ← natField j name
  unless id < 2^64 do throw s!"{name}: ID outside uint64"
  return id

private structure Scratch where
  saved : Nat
  temporary : Nat

private structure Config where
  scratch : RegisterClass → Scratch
  slots : Nat

private def decodeScratch (j : Json) : Decode Scratch := do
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
  let mut offsets := []
  for slot in slots do
    fields slot ["kind", "offset"]
    let kind ← (← slot.getObjVal? "kind").getStr?
    unless ["incoming_parameter", "local_or_temporary", "outgoing_call_argument", "spill_slot"].contains kind do
      throw s!"unknown stack kind '{kind}'"
    let offset ← (← slot.getObjVal? "offset").getInt?
    unless -2147483648 ≤ offset && offset ≤ 2147483647 do throw "stack offset outside int32"
    if offsets.contains offset then throw s!"duplicate stack offset {offset}"
    offsets := offset :: offsets
  return ⟨(fun | .gpr => gpr | .simd => simd), slots.size⟩

def classLetter : RegisterClass → String
  | .gpr => "x"
  | .simd => "v"

private def location (cfg : Config) (cls : RegisterClass) (s : String) :
    Decode (ProgramLocation cls) := do
  unless s.startsWith (classLetter cls) do throw s!"wrong register class in '{s}'"
  let rest := s.drop 1
  let stack := rest.startsWith "stack"
  let digits := if stack then rest.drop 5 else rest
  let some n := digits.toNat? | throw s!"invalid location '{s}'"
  unless digits.toString == toString n do throw s!"noncanonical location '{s}'"
  if stack then
    unless n < cfg.slots do throw s!"unknown stack slot '{s}'"
    return .stack ⟨n⟩
  unless n < 64 do throw s!"register out of range '{s}'"
  let pair := cfg.scratch cls
  if n == pair.saved || n == pair.temporary then throw s!"reserved scratch register '{s}'"
  return .reg ⟨n⟩

private def checkedPhase {cls : RegisterClass} (writes : Provenance (ProgramLocation cls)) :
    Decode (ParallelTransfer cls) := do
  if h : (writes.map Assignment.dst).Nodup then return ⟨writes, h⟩
  else throw "duplicate destination within a phase"

private def decodePhase (cfg : Config) (j : Json) :
    Decode (ParallelTransfer .gpr × ParallelTransfer .simd) := do
  let mut gpr := []
  let mut simd := []
  for pair in ← j.getArr? do
    let #[.str dst, .str src] ← pair.getArr? | throw "expected [destination, source]"
    if dst.startsWith "x" then
      gpr := ⟨← location cfg .gpr dst, ← location cfg .gpr src⟩ :: gpr
    else
      simd := ⟨← location cfg .simd dst, ← location cfg .simd src⟩ :: simd
  return (← checkedPhase gpr.reverse, ← checkedPhase simd.reverse)

private def sequenceField (cfg : Config) (j : Json) (name : String) : Decode Sequence := do
  let phases ← (← (← j.getObjVal? name).getArr?).toList.mapM (decodePhase cfg)
    |>.mapError fun e => s!"{name}: {e}"
  return fun | .gpr => phases.map Prod.fst | .simd => phases.map Prod.snd

private def decodeEdge (cfg : Config) (j : Json) : Decode (Edge Sequence) := do
  return ⟨⟨← idField j "target"⟩, ← sequenceField cfg j "transfers"⟩

private def decodeTerminator (cfg : Config) (j : Json) : Decode AllocatedTerminator := do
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

private def decodeBlock (cfg : Config) (j : Json) : Decode (BlockId × AllocatedBlock) := do
  fields j ["id", "entry", "body", "terminator"]
  let id : BlockId := ⟨← idField j "id"⟩
  let entry ← sequenceField cfg j "entry"
  let body ← (← (← j.getObjVal? "body").getArr?).toList.mapM fun i => do
    fields i ["id", "before"]
    return Instruction.mk ⟨← idField i "id"⟩ (← sequenceField cfg i "before")
  let term ← j.getObjVal? "terminator"
  return (id, ⟨entry, body, ← sequenceField cfg term "before", ← decodeTerminator cfg term⟩)

private def slotsUsed {cls : RegisterClass} (phases : TransferSequence cls) : List Nat :=
  phases.flatMap fun p => p.assignments.flatMap fun a =>
    [a.dst, a.src].filterMap fun | .stack slot => some slot.index | .reg _ => none

private def validateSequence (s : Sequence) : Decode Unit := do
  let gpr := slotsUsed (s .gpr)
  for n in slotsUsed (s .simd) do
    if gpr.contains n then throw s!"conflicting classes for stack slot {n} in one sequence"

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
  unless (← natField j "version") == 1 do throw "unsupported version"
  let cfg ← decodeConfig j
  let blocks ← (← j.getObjVal? "blocks").getArr?
  if blocks.isEmpty then throw "expected at least one block"
  let fixture := Fixture.mk (← blocks.toList.mapM (decodeBlock cfg))
  validate fixture
  return fixture

end CloverJIT.MaterializerDifferential
