import CloverJIT.AllocationDifferential.Format

open CloverJIT Allocation AllocationDifferential

private def input := include_str "fixtures/allocation.json"

private def parse (text : String) : IO Problem := do
  match Lean.Json.parse text >>= decodeProblem with
  | .ok p => return p
  | .error msg => throw (IO.userError msg)

private def reject (old new msg : String) (fixture := input) : IO Unit := do
  let text := fixture.replace old new
  let .ok json := Lean.Json.parse text | throw (IO.userError "invalid test JSON")
  match decodeProblem json with
  | .ok _ => throw (IO.userError s!"accepted replacement {old} → {new}")
  | .error e => unless e.contains msg do throw (IO.userError s!"expected {msg}, got {e}")

-- Both arms target parameter 12. The argument ranges overlap, so only the
-- first request can join its argument to 12 and the reused result 13.
private def checkPacking (p : Problem) (first : Nat) : IO Unit := do
  let bundles := pack p.scan p.requests
  unless bundles.size == 2 && bundles.any (fun b =>
      let anchors := b.occurrences.map (·.anchor)
      anchors.contains (.result ⟨first⟩) && anchors.contains (.result ⟨12⟩) &&
        anchors.contains (.result ⟨13⟩)) do
    throw (IO.userError "packing ignored connection order")

#guard Frequencies.ofLoopDepth 0 == 1
#guard Frequencies.ofLoopDepth 3 == 1000
#guard Frequencies.ofLoopDepth 10 == 1000000000

private def checkFrequencies (p : Problem) : IO Unit := do
  let runs := "[[0, 1], [6, 10]]"
  let expanded ← parse (input.replace runs
    "[[0, 1], [2, 1], [6, 10], [10, 10], [12, 100], [16, 1]]")
  let fs := expanded.frequencies
  unless fs.size == 4 do throw (IO.userError "uncoalesced frequency table")
  for i in [:24] do
    let expected := if i < 6 then 1 else if i < 12 then 10 else if i < 16 then 100 else 1
    unless fs.lookup i == expected do throw (IO.userError s!"wrong frequency at {i}")
  -- Both marked occurrences are hot. Coverage [1,5), [7,9), [9,10)
  -- omits the two-position gap and includes unmarked occurrences.
  let some b := (pack p.scan p.requests).find? (fun b =>
    b.occurrences.any (fun o => o.anchor == .result ⟨12⟩))
    | throw (IO.userError "missing packed parameter")
  let priority := (Slice.whole b).priority p.weight b.occurrences none
  unless priority == ⟨0, 1024 * 20 / 7⟩ do throw (IO.userError "incorrect eviction priority")
  unless p.weight (ty := .gpr64Raw) [] [⟨2, 4⟩] == 0 do throw (IO.userError "nonzero bridge weight")
  reject runs "[]" "position zero"
  reject runs "[[2, 10]]" "position zero"
  reject runs "[[0, 1], [5, 10]]" "Early"
  reject runs "[[0, 1], [6, 1], [4, 10]]" "increase"
  reject runs "[[0, 1], [0, 10]]" "increase"
  reject runs "[[0, 0]]" "frequency outside"
  reject runs "[[0, 1000000001]]" "frequency outside"

private def checkIntegerBounds (p : Problem) : IO Unit := do
  let _ ← parse ((input.replace "13" "4294967295").replace "7, 0" "4294967295, 0")
  reject "13" "4294967296" "uint32"
  reject "7, 0" "4294967296, 0" "uint32"
  let max := "18446744073709551615"
  let overflow := "18446744073709551616"
  let _ ← parse (input.replace "13, 0" ("13, " ++ max))
  reject "13, 0" ("13, " ++ overflow) "uint64"
  reject "[6, 10]" ("[" ++ overflow ++ ", 10]") "uint64"
  let high := input.replace r#""position": 7"# r#""position": 18446744073709551611"#
  let _ ← parse ((high.replace r#""position": 8"# r#""position": 18446744073709551612"#).replace
    r#""position": 9"# r#""position": 18446744073709551613"#)
  reject r#""position": 9"# r#""position": 18446744073709551614"# "next position"
  let _ ← parse (input.replace "-8" "-2147483648")
  reject "-8" "-2147483649" "int32"
  reject "-8" "2147483648" "int32"
  let bs := pack p.scan p.requests
  let split := r#"{"split":{"bundle":["result",10],"slice":0,"index":1,"transfer":4}}"#
  let place := r#"{"place":{"bundle":["result",10],"slice":0,"location":{"spill":3,"size":8}}}"#
  for (action, field) in [(split, r#""slice":0"#), (split, r#""index":1"#),
                          (split, r#""transfer":4"#), (place, r#""spill":3"#),
                          (place, r#""size":8"#)] do
    let text := action.replace field ((field.dropEnd 1).toString ++ overflow)
    let j ← IO.ofExcept (Lean.Json.parse text)
    let .error msg := decodeAction p.config bs j
      | throw (IO.userError s!"accepted overflowing {field}")
    unless msg.contains "uint64" do throw (IO.userError msg)

private def checkReusedInputs : IO Unit := do
  let reuse := r#"["same_as_input", ["operand", 13, 0], ["result", 13]]"#
  reject reuse (reuse.replace r#"["result", 13]"# r#"["result", 14]"#) "instruction mismatch"
  reject reuse (reuse ++ ", " ++ reuse) "duplicate same_as_input destination"
  let use := r#"{"position": 8, "kind": "use", "anchor": ["operand", 13, 0],
       "requirement": "x0"}"#
  reject reuse (reuse ++ ", " ++ reuse.replace "13, 0" "13, 1")
    "duplicate same_as_input destination" (input.replace use (use ++ ", " ++ use.replace "13, 0" "13, 1"))
  -- The same live range can supply a reused operand at another instruction.
  let laterUse := (use.replace "13, 0" "14, 0").replace "8" "10"
  let laterResult := r#"{"type": "gpr64_raw", "occurrences": [
    {"position": 11, "kind": "def", "anchor": ["result", 14],
     "requirement": "any_register"}]},"#
  let repeated := (input.replace use (use ++ ", " ++ laterUse)).replace
    reuse (reuse ++ ", " ++ reuse.replace "13" "14")
  let _ ← parse (repeated.replace r#""live_ranges": ["# (r#""live_ranges": ["# ++ laterResult))

def main : IO Unit := do
  checkReusedInputs
  if (Lean.Json.parse "{" >>= decodeProblem).isOk then
    throw (IO.userError "accepted malformed JSON")
  let p ← parse input
  unless p.feasible do throw (IO.userError "expected feasible scan")
  checkIntegerBounds p
  checkPacking p 10
  checkFrequencies p
  let a := r#"["block_edge", ["edge_argument", 7, 0], ["result", 12]]"#
  let b := r#"["block_edge", ["edge_argument", 8, 0], ["result", 12]]"#
  let swapped := include_str "fixtures/allocation-reversed.json"
  checkPacking (← parse swapped) 11
  let noRegs ← parse (input.replace r#""allocatable": [0, 1]"# r#""allocatable": []"#)
  if noRegs.feasible then throw (IO.userError "empty GPR pool satisfied register demands")
  let clash ← parse (input.replace r#""position": 3"# r#""position": 1"# |>.replace
    r#""any_register""# r#""xstack0""#)
  if clash.feasible then throw (IO.userError "overlapping fixed definitions accepted")
  for (name, letter) in [("gpr64_tagged", "t"), ("simd64", "d"),
      ("gpr32_raw", "w"), ("simd128", "q")] do
    let text := ((input.replace "gpr64_raw" name).replace "xstack0" (letter ++ "stack0")).replace
      "x0" (letter ++ "0")
    let size := if letter == "w" then 4 else if letter == "q" then 16 else 8
    let _ ← parse (text.replace r#""size": 8"# (s!"\"size\": {size}"))
  let extra := r#"{"type": "gpr64_raw", "occurrences": [
    {"position": 12, "kind": "def", "anchor": ["temporary", 14, 0],
     "requirement": "any_register"}]},
    {"type": "gpr64_raw", "occurrences": [
    {"position": 13, "kind": "def", "anchor": ["clobber", 14, 0],
     "requirement": "x2"}]},"#
  let _ ← parse (input.replace r#""live_ranges": ["# (r#""live_ranges": ["# ++ extra))
  reject r#""version": 1"# r#""version": 2"# "unsupported version"
  reject r#""version": 1"# r#""version": 1, "requests": []"# "unexpected field"
  reject r#""allocatable": [0, 1]"# r#""allocatable": [0, 0]"# "invalid register"
  reject r#""allocatable": [0, 1]"# r#""allocatable": [0, 17]"# "invalid register"
  reject r#""allocatable": [0, 1]"# r#""allocatable": [64]"# "out of range"
  reject r#""saved": 16"# r#""saved": 17"# "scratch"
  reject "incoming_parameter" "spill_slot" "fixed cell cannot be a spill slot"
  -- Unused fixture cells impose no constraints on the scan.
  let twoCells := input.replace r#""size": 8"# r#""size": 8}, {"kind": "incoming_parameter", "byte_offset": -4, "size": 8"#
  let _ ← parse twoCells
  reject "x0" "xstack1" "overlapping" twoCells
  let _ ← parse (twoCells.replace "x0" "xstack0")
  reject r#""size": 8"# r#""size": 4"# "invalid fixed"
  reject "xstack0" "xstack1" "unknown stack"
  reject "x0" "x16" "invalid fixed"
  reject "x0" "d0" "wrong allocation type"
  reject "x0" "x01" "noncanonical"
  reject r#"["result", 11]"# r#"["result", 10]"# "duplicate occurrence anchor"
  reject r#""position": 4"# r#""position": 5"# "ill-formed"
  reject r#""kind": "use""# r#""kind": "def""# "ill-formed"
  reject a b "incompatible bindings"
  reject a (a.replace "12" "45") "invalid connection"
  reject "same_as_input" "block_edge" "expected edge argument"
  reject a (a.replace r#"["result", 12]"# r#"["operand", 12, 0]"#) "expected parameter result"
  IO.println "Allocator format tests passed"
