import CloverJIT.Allocation.IndexBound
import CloverJIT.Allocation.Frequency
import CloverJIT.Allocation.Strategy
import CloverJIT.AllocationDifferential.BundleOrder
import CloverJIT.AllocationDifferential.Target
import CloverJIT.DifferentialFormat

namespace CloverJIT.AllocationDifferential

open Lean (Json)
open AArch64 Allocation MaterializerDifferential DifferentialFormat

/-- The runner can use targetLaws and pack_correct directly. Feasibility
    stays separate so fixtures can exercise a blocked allocation. -/
structure Problem where
  config : Config
  frequencies : Frequencies
  scan : LiveRangeScan target
  valid : config.Valid
  wellFormed : WellFormed (machine config) scan

def Problem.requests (p : Problem) := p.scan.connections.map Connection.request

def Problem.weight (p : Problem) : Weight target := p.frequencies.weight

def Problem.feasible (p : Problem) : Bool := decide (Feasible (machine p.config) p.scan)

private def uint64 (j : Json) : Decode Nat := do
  let n ← j.getNat?
  unless n < 2^64 do throw "integer outside uint64"
  return n

private def uint64Field (j : Json) (name : String) : Decode Nat := do
  (uint64 (← j.getObjVal? name)).mapError fun e => s!"{name}: {e}"

private def decodeFrequencies (j : Json) : Decode Frequencies := do
  let entries ← j.getArr?
  if entries.isEmpty then throw "expected a frequency at position zero"
  let mut fs : Frequencies := #[]
  let mut previous := none
  for entry in entries do
    let #[pos, count] ← entry.getArr? | throw "expected [start, frequency]"
    let start ← uint64 pos
    let frequency ← count.getNat?
    match previous with
    | none => unless start == 0 do throw "expected a frequency at position zero"
    | some p => unless p < start do throw "frequency starts must increase"
    unless early start == start do throw "frequency must start at Early"
    unless 1 ≤ frequency && frequency ≤ Frequencies.ofLoopDepth 9 do
      throw "frequency outside 1..1000000000"
    previous := some start
    if fs.back?.map (·.frequency) != some frequency then
      fs := fs.push ⟨start, frequency⟩
  return fs

private def register (j : Json) : Decode (Fin 64) := do
  let n ← j.getNat?
  if h : n < 64 then return ⟨n, h⟩
  else throw s!"register out of range: {n}"

private def decodeClass (j : Json) : Decode ClassConfig := do
  fields j ["allocatable", "saved", "temporary"]
  let regs ← (← (← j.getObjVal? "allocatable").getArr?).toList.mapM register
  return ⟨regs, ← register (← j.getObjVal? "saved"), ← register (← j.getObjVal? "temporary")⟩

private def decodeCell (j : Json) : Decode StackCell := do
  fields j ["kind", "byte_offset", "size"]
  let area ← stackArea (← (← j.getObjVal? "kind").getStr?)
  if area == .spillSlot then throw "fixed cell cannot be a spill slot"
  let offset ← (← j.getObjVal? "byte_offset").getInt?
  unless -(2^31) ≤ offset && offset < 2^31 do throw "byte_offset outside int32"
  let size ← uint64Field j "size"
  unless [4, 8, 16].contains size do throw "expected a 4, 8 or 16 byte fixed cell"
  return ⟨⟨area, offset⟩, size⟩

private def decodeConfig (j : Json) : Decode Config := do
  fields j ["gpr", "simd", "fixed_cells"]
  let gpr ← decodeClass (← j.getObjVal? "gpr")
  let simd ← decodeClass (← j.getObjVal? "simd")
  let cells ← (← (← j.getObjVal? "fixed_cells").getArr?).toList.mapM decodeCell
  return ⟨(fun | .gpr => gpr | .simd => simd), cells⟩

private def decodeType (j : Json) : Decode AllocationType := do
  match ← j.getStr? with
  | "gpr32_raw" => return .gpr32Raw
  | "gpr64_raw" => return .gpr64Raw
  | "gpr64_tagged" => return .gpr64Tagged
  | "simd64" => return .simd64
  | "simd128" => return .simd128
  | name => throw s!"unknown allocation type '{name}'"

private def ownerId (j : Json) : Decode Nat := do
  let n ← j.getNat?
  unless n < 2^32 do throw "instruction or edge ID outside uint32"
  return n

private def anchor (j : Json) : Decode OccurrenceAnchor := do
  match ← j.getArr? with
  | #[.str "result", id] => return .result ⟨← ownerId id⟩
  | #[.str "operand", id, i] => return .operand ⟨← ownerId id⟩ (← uint64 i)
  | #[.str "temporary", id, i] => return .temporary ⟨← ownerId id⟩ (← uint64 i)
  | #[.str "clobber", id, i] => return .clobber ⟨← ownerId id⟩ (← uint64 i)
  | #[.str "edge_argument", id, i] => return .edgeArgument ⟨← ownerId id⟩ (← uint64 i)
  | _ => throw "invalid occurrence anchor"

private def occurrence (cfg : Config) (t : AllocationType) (j : Json) :
    Decode (Occurrence target t) := do
  fields j ["position", "kind", "anchor", "requirement"]
  let kind ← match ← (← j.getObjVal? "kind").getStr? with
    | "def" => pure OccurrenceKind.defn
    | "use" => pure OccurrenceKind.use
    | k => throw s!"unknown occurrence kind '{k}'"
  let req : LocationRequirement target t ← match ← (← j.getObjVal? "requirement").getStr? with
    | "any_location" => pure (.anyLocation .none)
    | "any_location_prefer_register" => pure (.anyLocation .preferRegister)
    | "any_register" => pure .anyRegister
    | name => do
      let loc ← location (fun n => cfg.fixedCells[n]?.map StackCell.location) t name
      unless (machine cfg).validFixed loc do throw s!"invalid fixed location '{name}'"
      pure (.fixedLocation loc)
  let position ← uint64Field j "position"
  unless next position < 2^64 do throw "next position outside uint64"
  return ⟨position, kind, ← anchor (← j.getObjVal? "anchor"), req⟩

private def liveRange (cfg : Config) (j : Json) : Decode (LiveRange target) := do
  fields j ["type", "occurrences"]
  let t ← decodeType (← j.getObjVal? "type")
  let os ← (← (← j.getObjVal? "occurrences").getArr?).toList.mapM (occurrence cfg t)
  return ⟨t, os⟩

private def connection (j : Json) : Decode Connection := do
  match ← j.getArr? with
  | #[.str "block_edge", arg, param] =>
    let .edgeArgument e i ← anchor arg | throw "expected edge argument"
    let .result id ← anchor param | throw "expected parameter result"
    return .blockEdge e i id
  | #[.str "same_as_input", input, result] =>
    let .operand id i ← anchor input | throw "expected reused operand"
    let .result dst ← anchor result | throw "expected instruction result"
    unless id == dst do throw "same_as_input instruction mismatch"
    return .sameAsInput id i
  | _ => throw "invalid connection"

def decodeProblem (j : Json) : Decode Problem := do
  fields j ["version", "target", "frequencies", "live_ranges", "connections"]
  unless (← uint64Field j "version") == 1 do throw "unsupported version"
  let cfg ← decodeConfig (← j.getObjVal? "target")
  if h : cfg.Valid then
    let frequencies ← decodeFrequencies (← j.getObjVal? "frequencies")
    let ranges ← (← (← j.getObjVal? "live_ranges").getArr?).toList.mapM (liveRange cfg)
    let connections ← (← (← j.getObjVal? "connections").getArr?).toList.mapM connection
    let scan : LiveRangeScan target := ⟨ranges, connections⟩
    if wf : WellFormed (machine cfg) scan then
      unless scan.indexBound ≤ 2^32 do throw "register allocation exceeds 32-bit index capacity"
      return ⟨cfg, frequencies, scan, h, wf⟩
    else
      if let some i := ranges.findIdx? (fun r => !decide (WellFormedRange (machine cfg) r)) then
        throw s!"ill-formed live range {i}"
      unless scan.anchors.Nodup do throw "duplicate occurrence anchor"
      if let some i := connections.findIdx? (fun c => !c.valid scan) then
        throw s!"invalid connection {i}"
      unless scan.reusedResults.Nodup do throw "duplicate same_as_input destination"
      unless scan.FixedAlias (machine cfg) do throw "partially overlapping fixed cells"
      throw "incompatible bindings on the same edge"
  else
    unless (cfg.registers .gpr).Valid do throw "invalid register pool or scratch pair for GPR"
    throw "invalid register pool or scratch pair for SIMD"

private def placement (cfg : Config) (t : AllocationType) (j : Json) :
    Decode (Location target t) := do
  if let .str name := j then
    return .physical (← location (fun n => cfg.fixedCells[n]?.map StackCell.location) t name)
  fields j ["spill", "size"]
  return .spill ⟨← uint64Field j "size", ← uint64Field j "spill"⟩

/-- First anchors identify the bundles that determine the access type. The current slice index and all
    placement and cut constraints are checked only when the action runs. -/
def decodeAction (cfg : Config) (bs : Array (Bundle target)) (j : Json) :
    Decode (StepRecord bs) := do
  let place := (← j.getObj?).contains "place"
  let key := if place then "place" else "split"
  fields j [key]
  let body ← j.getObjVal? key
  let id ← anchor (← body.getObjVal? "bundle")
  let n ← uint64Field body "slice"
  if let some i := bs.findFinIdx? (fun b => firstAnchor b == some id) then
    let sl : SliceId bs.size := ⟨i, n⟩
    if place then
      fields body ["bundle", "slice", "location"]
      let loc ← placement cfg bs[sl.bundle].allocationType (← body.getObjVal? "location")
      return ⟨sl, .place loc⟩
    else
      fields body ["bundle", "slice", "index", "transfer"]
      let point ← body.getObjVal? "transfer"
      let transfer ← if point == .null then pure none else some <$> uint64 point
      return ⟨sl, .split ⟨← uint64Field body "index", transfer⟩⟩
  else throw s!"unknown bundle {repr id}"

end CloverJIT.AllocationDifferential
