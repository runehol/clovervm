import CloverJIT.AllocationDifferential.Runner

open Lean (Json toJson)
open CloverJIT Allocation AllocationDifferential MaterializerDifferential

private def input := include_str "fixtures/allocation.json"
private def actionInput := include_str "fixtures/allocation-actions.json"
private def reference := include_str "fixtures/allocation.reference.expected.json"
private def expected := include_str "fixtures/allocation.expected.json"

private abbrev Req := LocationRequirement target .gpr64

private def occ (r : Req) : Occurrence target .gpr64 :=
  ⟨4, .use, .operand ⟨1⟩ 0, r, true⟩

private def checkSummary (p : Problem) : IO Unit := do
  let summarizeAt := fun (rs : List Req) => summarize (machine p.config) 2 (rs.map occ)
  let reg : Req := .fixedLocation (.reg 1)
  let outside : Req := .fixedLocation (.reg 2)
  let stack : Req := .fixedLocation (.stack ⟨0, -8⟩)
  let .ok .anyLocation := summarizeAt [] | throw (IO.userError "empty slice")
  let .ok (.fixedLocation (.reg r)) := summarizeAt [.anyRegister, reg, reg, .anyLocation]
    | throw (IO.userError "lost fixed register")
  unless r.val == 1 do throw (IO.userError "wrong fixed register")
  let .ok (.fixedLocation (.stack cell)) := summarizeAt [stack, .fixedLocation (.stack ⟨1, -8⟩)]
    | throw (IO.userError "aliased cells conflict")
  unless cell.index == 0 do throw (IO.userError "lost first fixed cell spelling")
  for rs in [[reg, outside], [outside, .anyRegister], [.anyRegister, outside],
             [stack, .anyRegister], [.anyRegister, stack]] do
    let .error 3 := summarizeAt (rs ++ [reg]) | throw (IO.userError "wrong conflict index")

private def expectField (j : Json) (name : String) (want : Json) : IO Unit := do
  unless (j.getObjVal? name).toOption == some want do
    throw (IO.userError s!"expected {name} = {want.compress} in {j.compress}")

private def checkSteps (initial steps : Json) (accepted : List Bool) : IO (Array Json) := do
  let .arr rows := steps | throw (IO.userError "expected steps array")
  unless rows.size == accepted.length do throw (IO.userError "wrong step count")
  let mut before := initial
  let mut states := #[]
  for row in rows, ok in accepted do
    expectField row "accepted" (toJson ok)
    let after ← IO.ofExcept (row.getObjVal? "assignment")
    unless ok || before == after do throw (IO.userError "rejection changed the assignment")
    states := states.push after
    before := after
  return states

private def checkActions : IO Unit := do
  let j ← IO.ofExcept (Lean.Json.parse input)
  let actions ← IO.ofExcept (Lean.Json.parse r#"[
    {"place":{"bundle":["result", 10],"slice":0,"location":"x0"}},
    {"split":{"bundle":["result", 10],"slice":0,"index":2,"transfer":null}},
    {"place":{"bundle":["result", 10],"slice":0,"location":"xstack0"}},
    {"split":{"bundle":["result", 10],"slice":0,"index":1,"transfer":4}},
    {"place":{"bundle":["result", 10],"slice":0,"location":"xstack0"}},
    {"place":{"bundle":["result", 10],"slice":1,"location":"x0"}},
    {"place":{"bundle":["result", 11],"slice":1,"location":"x1"}},
    {"place":{"bundle":["result", 11],"slice":0,"location":"x16"}},
    {"place":{"bundle":["result", 11],"slice":0,"location":"x1"}}
  ]"#)
  let result ← IO.ofExcept (run (j.setObjVal! "actions" actions))
  let states ← checkSteps (← IO.ofExcept (result.getObjVal? "assignment"))
    (← IO.ofExcept (result.getObjVal? "steps"))
    [false, true, true, false, false, true, false, false, true]
  let some (.arr #[.arr #[left, right], .arr #[other]]) := states.back?
    | throw (IO.userError "wrong assignment after independent cut")
  expectField left "location" (.str "xstack0")
  expectField left "outgoing" .null
  expectField right "location" (.str "x0")
  expectField right "incoming" .null
  expectField other "location" (.str "x1")
  let empty ← IO.ofExcept (run (j.setObjVal! "actions" (.arr #[])))
  expectField empty "steps" (.arr #[])
  let pub ← IO.ofExcept (result.getObjVal? "publication")
  expectField pub "splits" (.arr #[])
  expectField pub "edges" (← IO.ofExcept (Lean.Json.parse
    r#"[{"edge":7,"moves":[["x0","xstack0"]]},{"edge":8,"moves":[["x0","x1"]]}]"#))

-- At equal structural rank, changing only the frequency table reverses
-- the priorities. The two bundles cover seven and two positions.
private def checkWeights : IO Unit := do
  let text := (input.replace "xstack0" "any_location").replace "x0" "any_register"
  let actions ← IO.ofExcept (Lean.Json.parse r#"[
    {"place":{"bundle":["result", 11],"slice":0,"location":"x0"}},
    {"place":{"bundle":["result", 10],"slice":0,"location":"x0"}},
    {"place":{"bundle":["result", 11],"slice":0,"location":"x0"}}
  ]"#)
  for hot in [true, false] do
    let j ← IO.ofExcept (Lean.Json.parse (if hot then text else text.replace "[6, 10]" "[6, 1]"))
    let result ← IO.ofExcept (run (j.setObjVal! "actions" actions))
    let states ← checkSteps (← IO.ofExcept (result.getObjVal? "assignment"))
      (← IO.ofExcept (result.getObjVal? "steps")) [true, hot, false]
    let some (.arr #[.arr #[x], .arr #[y]]) := states.back?
      | throw (IO.userError "wrong assignment after rank-zero eviction")
    expectField x "location" (if hot then .str "x0" else .null)
    expectField y "location" (if hot then .null else .str "x0")

private def withRanges (ranges : Json) : IO Json := do
  let j ← IO.ofExcept (Lean.Json.parse input)
  return (j.setObjVal! "live_ranges" ranges).setObjVal! "connections" (.arr #[])

private def checkSlices : IO Unit := do
  let j ← withRanges (← IO.ofExcept (Lean.Json.parse r#"[{"type":"gpr64","occurrences":[
    {"position":1,"kind":"def","anchor":["result",0],
     "requirement":"any_location","benefits_from_register":false},
    {"position":4,"kind":"use","anchor":["operand",1,0],
     "requirement":"x0","benefits_from_register":true},
    {"position":4,"kind":"use","anchor":["operand",1,1],
     "requirement":"any_register","benefits_from_register":true}]}]"#))
  let actions ← IO.ofExcept (Lean.Json.parse r#"[
    {"split":{"bundle":["result", 0],"slice":0,"index":1,"transfer":3}},
    {"split":{"bundle":["result", 0],"slice":0,"index":1,"transfer":4}},
    {"split":{"bundle":["result", 0],"slice":1,"index":2,"transfer":4}},
    {"place":{"bundle":["result", 0],"slice":0,"location":{"spill":3,"size":4}}},
    {"place":{"bundle":["result", 0],"slice":0,"location":{"spill":3,"size":8}}},
    {"place":{"bundle":["result", 0],"slice":1,"location":"x0"}},
    {"place":{"bundle":["result", 0],"slice":2,"location":"x1"}}
  ]"#)
  let result ← IO.ofExcept (run (j.setObjVal! "actions" actions))
  let states ← checkSteps (← IO.ofExcept (result.getObjVal? "assignment"))
    (← IO.ofExcept (result.getObjVal? "steps")) [false, true, true, false, true, true, true]
  let pub ← IO.ofExcept (result.getObjVal? "publication")
  -- One fixed cell precedes spill 3. Both transfers read that same incoming slot.
  expectField pub "splits" (← IO.ofExcept (Lean.Json.parse
    r#"[{"position":4,"moves":[["x0","xstack4"],["x1","xstack4"]]}]"#))
  let some (.arr #[.arr #[source, x, y]]) := states.back?
    | throw (IO.userError "wrong assignment shape")
  expectField source "outgoing" (toJson 4)
  expectField source "location" (Json.mkObj [("spill", toJson 3), ("size", toJson 8)])
  expectField x "requirement" (.str "x0")
  expectField x "rank" (toJson 3)
  expectField y "location" (.str "x1")
  for dest in [x, y] do
    expectField dest "incoming" (toJson 4)
    expectField dest "outgoing" .null

-- Round-trip the emitted JSON through the explicit action runner, including
-- the successful prefix of a blocked allocation.
private def checkTrace (j result : Json) : IO (Array Json) := do
  let trace ← IO.ofExcept (result.getObjVal? "trace")
  let explicit ← IO.ofExcept (run (j.setObjVal! "actions" trace))
  let initial ← IO.ofExcept (explicit.getObjVal? "assignment")
  let steps ← IO.ofExcept (explicit.getObjVal? "steps")
  let actions ← IO.ofExcept trace.getArr?
  let states ← checkSteps initial steps (List.replicate actions.size true)
  expectField result "assignment" (states.back?.getD initial)
  for key in ["publication", "publication_error"] do
    unless (explicit.getObjVal? key).toOption == (result.getObjVal? key).toOption do
      throw (IO.userError s!"trace changed {key}")
  return states

private def withoutRegisters (j : Json) : IO Json := do
  let mut config ← IO.ofExcept (j.getObjVal? "target")
  for name in ["gpr", "simd"] do
    let pool ← IO.ofExcept (config.getObjVal? name)
    config := config.setObjVal! name (pool.setObjVal! "allocatable" (.arr #[]))
  return j.setObjVal! "target" config

private def checkBundleOrder : IO Unit := do
  for text in [input, actionInput] do
    let j ← IO.ofExcept (Lean.Json.parse text)
    let ranges ← IO.ofExcept ((j.getObjVal? "live_ranges") >>= Json.getArr?)
    let reversed := j.setObjVal! "live_ranges" (.arr ranges.reverse)
    for mode in [Mode.inspect, .reference] do
      unless (← IO.ofExcept (run j mode)) == (← IO.ofExcept (run reversed mode)) do
        throw (IO.userError "bundle order depends on scan order")
  -- Result 12 belongs to the bundle starting at result 20, after result 15.
  let text := (input.replace r#"["result", 10]"# r#"["result", 20]"#).replace
    r#"["result", 11]"# r#"["result", 15]"#
  let j ← IO.ofExcept (Lean.Json.parse text)
  let report ← IO.ofExcept (run j)
  let .arr #[_, merged] ← IO.ofExcept (report.getObjVal? "bundles")
    | throw (IO.userError "missing merged bundle")
  let anchors ← IO.ofExcept ((merged.getObjVal? "anchors") >>= Json.getArr?)
  unless anchors[0]? == some (.arr #[.str "result", toJson 20]) do
    throw (IO.userError "wrong first anchor")
  let actions ← IO.ofExcept (Lean.Json.parse
    r#"[{"place":{"bundle":["result",12],"slice":0,"location":"x0"}}]"#)
  if (run (j.setObjVal! "actions" actions)).isOk then
    throw (IO.userError "accepted a non-leading anchor")

private def checkReference : IO Unit := do
  let j ← IO.ofExcept (Lean.Json.parse actionInput)
  -- The first four actions leave the two halves of a split in x0.
  -- Placing the temporary in x1 keeps the split an identity.
  let actions ← IO.ofExcept ((j.getObjVal? "actions") >>= Json.getArr?)
  let prefixActions := actions.extract 0 4
  let unfinished ← IO.ofExcept (run (j.setObjVal! "actions" (.arr prefixActions)))
  for key in ["publication", "publication_error"] do
    if (unfinished.getObjVal? key).isOk then throw (IO.userError s!"partial result has {key}")
  let last ← IO.ofExcept (Lean.Json.parse r#"{"place":{"bundle":["temporary", 1, 0],"slice":0,"location":"x1"}}"#)
  let identity ← IO.ofExcept (run (j.setObjVal! "actions" (.arr (prefixActions.push last))))
  expectField (← IO.ofExcept (identity.getObjVal? "publication")) "splits" (.arr #[])
  let plain := Json.obj ((← IO.ofExcept j.getObj?).erase "actions")
  let result ← IO.ofExcept (run j .reference)
  unless result == (← IO.ofExcept (run plain .reference)) do
    throw (IO.userError "fixture actions changed the strategy run")
  expectField result "outcome" (.str "complete")
  let states ← checkTrace j result
  let some (.arr #[.arr #[arg], .arr #[dst], .arr #[temp]]) := (states[2]? : Option Json)
    | throw (IO.userError "missing reference eviction")
  expectField arg "location" .null
  expectField dst "location" .null
  expectField temp "location" (.str "x0")
  let noRegs ← withoutRegisters j
  let blocked ← IO.ofExcept (run noRegs .reference)
  expectField blocked "feasible" (.bool false)
  expectField blocked "outcome" (.str "blocked")
  for key in ["publication", "publication_error"] do
    if (blocked.getObjVal? key).isOk then throw (IO.userError s!"blocked result has {key}")
  expectField blocked "blocked" (Json.mkObj [("bundle", Json.arr #[.str "result", toJson 0]), ("slice", toJson 1)])
  let partialStates ← checkTrace noRegs blocked
  let some (.arr #[.arr #[spilled, pending], _, _]) := partialStates.back?
    | throw (IO.userError "wrong blocked assignment")
  expectField spilled "location" (Json.mkObj [("spill", toJson 0), ("size", toJson 8)])
  expectField pending "location" .null
  let empty := plain.setObjVal! "live_ranges" (.arr #[])
  let done ← IO.ofExcept (run empty .reference)
  expectField done "outcome" (.str "complete")
  expectField done "trace" (.arr #[])
  expectField done "assignment" (.arr #[])
  let pub ← IO.ofExcept (done.getObjVal? "publication")
  for key in ["occurrences", "splits", "edges"] do expectField pub key (.arr #[])
  expectField (← IO.ofExcept (run empty)) "publication" pub

private def checkSpillPublication : IO Unit := do
  let rangeAt := fun (t : String) (i : Nat) =>
    let defn := Json.mkObj [("kind", .str "def"), ("position", toJson i),
      ("anchor", .arr #[.str "result", toJson i]), ("requirement", .str "any_location"),
      ("benefits_from_register", .bool false)]
    Json.mkObj [("type", .str t), ("occurrences", .arr #[defn])]
  let j ← withRanges (.arr #[rangeAt "gpr64" 1, rangeAt "simd64" 2, rangeAt "tagged_gpr64" 4])
  let actions := [1, 2, 4].map fun (i : Nat) =>
    Json.mkObj [("place", Json.mkObj [("bundle", Json.arr #[.str "result", toJson i]), ("slice", toJson 0),
      ("location", Json.mkObj [("spill", toJson 0), ("size", toJson 8)])])]
  let result ← IO.ofExcept (run (j.setObjVal! "actions" (toJson actions)))
  let pub ← IO.ofExcept (result.getObjVal? "publication")
  expectField pub "occurrences" (← IO.ofExcept (Lean.Json.parse
    r#"[[["result",1],"xstack1"],[["result",2],"dstack1"],[["result",4],"tstack1"]]"#))
  for (ty, size) in [("gpr32", 4), ("simd128", 16)] do
    let wide ← withRanges (.arr #[rangeAt ty 1])
    -- A register assignment of the same width still publishes.
    let inReg ← IO.ofExcept (run wide .reference)
    unless (inReg.getObjVal? "publication").isOk do throw (IO.userError "register not published")
    let noRegs ← withoutRegisters wide
    let spilled ← IO.ofExcept (run noRegs .reference)
    expectField spilled "outcome" (.str "complete")
    expectField spilled "publication_error" (.str "unsupported_spill_width")
    if (spilled.getObjVal? "publication").isOk then throw (IO.userError "published wrong width")
    let .arr #[.arr #[x]] ← IO.ofExcept (spilled.getObjVal? "assignment")
      | throw (IO.userError "lost completed assignment")
    expectField x "location" (Json.mkObj [("spill", toJson 0), ("size", toJson size)])
    let _ ← checkTrace noRegs spilled

def main : IO Unit := IO.FS.withTempDir fun temp => do
  let .ok p := Lean.Json.parse input >>= decodeProblem | throw (IO.userError "invalid fixture")
  checkActions
  checkWeights
  checkBundleOrder
  checkReference
  checkSummary p
  checkSlices
  checkSpillPublication
  let runner := (← IO.appPath).withFileName "allocator_lean"
  let file := temp / "allocation problem.json"
  let invoke := fun args => IO.Process.output { cmd := runner.toString, args := args }
  let reject := fun args => do
    let output ← invoke args
    unless output.exitCode == 1 && output.stdout.isEmpty &&
        output.stderr.startsWith "allocator_lean: " do
      throw (IO.userError s!"expected failure for {args}")
  reject #[]
  reject #["--reference"]
  reject #[file.toString]
  for text in ["{", "{}"] do
    IO.FS.writeFile file text
    reject #[file.toString]
  IO.FS.writeFile file input
  reject #[file.toString, file.toString]
  let output ← invoke #[file.toString]
  let .ok want := Lean.Json.parse expected | throw (IO.userError "invalid expected result")
  unless output.exitCode == 0 && output.stderr.isEmpty && (Lean.Json.parse output.stdout).toOption == some want do
    throw (IO.userError s!"CLI result mismatch: {output.stdout} {output.stderr}")
  reject #["--unknown", file.toString]
  let refOutput ← invoke #["--reference", file.toString]
  let wantRef ← IO.ofExcept (Lean.Json.parse reference)
  unless refOutput.exitCode == 0 && refOutput.stderr.isEmpty &&
      (Lean.Json.parse refOutput.stdout).toOption == some wantRef do
    throw (IO.userError s!"reference result mismatch: {refOutput.stdout} {refOutput.stderr}")
  let _ ← checkTrace (← IO.ofExcept (Lean.Json.parse input)) wantRef
  IO.FS.writeFile file (input.replace r#""allocatable": [0, 1]"# r#""allocatable": []"#)
  let blocked ← invoke #[file.toString]
  let .ok result := Lean.Json.parse blocked.stdout | throw (IO.userError "infeasible input rejected")
  unless blocked.exitCode == 0 && blocked.stderr.isEmpty do throw (IO.userError blocked.stderr)
  expectField result "feasible" (.bool false)
  -- Malformed actions fail the whole CLI invocation, even after a valid step.
  for bad in [actionInput.replace r#""bundle": ["temporary", 1, 0]"# r#""bundle": ["result", 99]"#,
              actionInput.replace r#""bundle": ["result", 0]"# r#""bundle": 0"#,
              actionInput.replace r#""x1""# r#""d1""#,
              actionInput.replace r#""slice": 1"# r#""slice": -1"#,
              actionInput.replace r#""transfer": 2"# r#""unexpected": 2"#,
              input.replace r#""version": 1"# r#""version": 1, "actions": null"#] do
    IO.FS.writeFile file bad
    reject #[file.toString]
    reject #["--reference", file.toString]
  IO.FS.writeFile file actionInput
  let evict ← invoke #[file.toString]
  unless evict.exitCode == 0 && evict.stderr.isEmpty do throw (IO.userError evict.stderr)
  let report ← IO.ofExcept (Lean.Json.parse evict.stdout)
  let states ← checkSteps (← IO.ofExcept (report.getObjVal? "assignment"))
    (← IO.ofExcept (report.getObjVal? "steps")) [true, true, true, true, true, false, true, true]
  let some (.arr #[.arr #[early, arg], .arr #[dst], .arr #[temp]]) := (states[4]? : Option Json)
    | throw (IO.userError "wrong eviction state")
  expectField early "location" (.str "x0")
  expectField arg "location" .null
  expectField dst "location" .null
  expectField temp "location" (.str "x0")
  let some (.arr #[.arr #[_, arg], .arr #[dst], _]) := states.back?
    | throw (IO.userError "missing final state")
  expectField arg "location" (.str "x1")
  expectField dst "location" (.str "x1")
  let pub ← IO.ofExcept (report.getObjVal? "publication")
  expectField pub "splits" (← IO.ofExcept (Lean.Json.parse
    r#"[{"position":2,"moves":[["x1","x0"]]}]"#))
  IO.println "Allocator runner tests passed"
