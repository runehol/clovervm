import CloverJIT.MaterializerDifferential.Target
import Lean.Data.Json.Parser

namespace CloverJIT.DifferentialFormat

open Lean (Json)
open AArch64 MaterializerDifferential

abbrev Decode := Except String

def fields (j : Json) (names : List String) : Decode Unit := do
  let obj ← j.getObj?
  for name in names do
    unless obj.contains name do throw s!"missing field '{name}'"
  for (name, _) in obj do
    unless names.contains name do throw s!"unexpected field '{name}'"

def natField (j : Json) (name : String) : Decode Nat := do
  (← j.getObjVal? name).getNat? |>.mapError fun e => s!"{name}: {e}"

def idField (j : Json) (name : String) : Decode Nat := do
  let id ← natField j name
  unless id < 2^64 do throw s!"{name}: ID outside uint64"
  return id

def stackArea (kind : String) : Decode StackArea :=
  match kind with
  | "incoming_parameter" => pure .incomingParameter
  | "frame_header" => pure .frameHeader
  | "outgoing_call_argument" => pure .outgoingCallArgument
  | "spill_slot" => pure .spillSlot
  | _ => throw s!"unknown stack kind '{kind}'"

/-- Decode typed physical accesses. Each runner checks its own reservation rules. -/
def location (cellAt : Nat → Option Cell) (ty : AllocationType) (s : String) :
    Decode (ProgramLocation target ty) := do
  unless s.startsWith (typeLetter ty) do throw s!"wrong allocation type in '{s}'"
  let rest := s.drop 1
  let stack := rest.startsWith "stack"
  let digits := if stack then rest.drop 5 else rest
  let some n := digits.toNat? | throw s!"invalid location '{s}'"
  unless digits.toString == toString n do throw s!"noncanonical location '{s}'"
  if stack then
    let some cell := cellAt n | throw s!"unknown stack slot '{s}'"
    return .stack ⟨n, cell⟩
  if h : n < 64 then
    return .reg ⟨n, h⟩
  else throw s!"register out of range '{s}'"

end CloverJIT.DifferentialFormat
