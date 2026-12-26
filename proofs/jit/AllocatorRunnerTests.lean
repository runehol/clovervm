import CloverJIT.AllocationDifferential.Runner

open Lean (Json toJson)
open CloverJIT Allocation AllocationDifferential MaterializerDifferential

private def input := include_str "fixtures/allocation.json"
private def actionInput := include_str "fixtures/allocation-actions.json"
private def reference := include_str "fixtures/allocation.reference.expected.json"
private def expected := include_str "fixtures/allocation.expected.json"

private abbrev Req := LocationRequirement target .gpr64Raw

private def occ (r : Req) : Occurrence target .gpr64Raw :=
  ⟨4, .use, .operand ⟨1⟩ 0, r⟩

private def checkSummary (p : Problem) : IO Unit := do
  let summarizeAt := fun (rs : List Req) => summarize (machine p.config) 2 (rs.map occ)
  let reg : Req := .fixedLocation (.reg 1)
  let outside : Req := .fixedLocation (.reg 2)
  let stack : Req := .fixedLocation (.stack ⟨0, -8⟩)
  let .ok (.anyLocation .none) := summarizeAt [] | throw (IO.userError "empty slice")
  let .ok (.anyLocation .none) := summarizeAt [.anyLocation .preferRegister]
    | throw (IO.userError "preference leaked into summary")
  let .ok (.fixedLocation (.reg r)) := summarizeAt [.anyRegister, reg, reg, .anyLocation .none]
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

private def checkSlices (result : Json) : IO Unit := do
  let states ← checkSteps (← IO.ofExcept (result.getObjVal? "assignment"))
    (← IO.ofExcept (result.getObjVal? "steps")) [false, true, true, false, true, true, true]
  let pub ← IO.ofExcept (result.getObjVal? "publication")
  -- One fixed cell precedes spill 0. Both transfers read that same incoming slot.
  expectField pub "splits" (← IO.ofExcept (Lean.Json.parse
    r#"[{"position":4,"moves":[["x0","xstack1"],["x1","xstack1"]]}]"#))
  let some (.arr #[.arr #[source, x, y]]) := states.back?
    | throw (IO.userError "wrong assignment shape")
  expectField source "outgoing" (toJson 4)
  expectField source "location" (Json.mkObj [("spill", toJson 0), ("size", toJson 8)])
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
  let replay := j.setObjVal! "actions" trace
  let explicit ← IO.ofExcept (run replay)
  let compact ← IO.ofExcept (run replay .compact)
  let initial ← IO.ofExcept (explicit.getObjVal? "assignment")
  let steps ← IO.ofExcept (explicit.getObjVal? "steps")
  let actions ← IO.ofExcept trace.getArr?
  let states ← checkSteps initial steps (List.replicate actions.size true)
  expectField result "assignment" (states.back?.getD initial)
  for key in ["publication", "publication_error"] do
    unless (explicit.getObjVal? key).toOption == (result.getObjVal? key).toOption do
      throw (IO.userError s!"trace changed {key}")
    unless (compact.getObjVal? key).toOption == (result.getObjVal? key).toOption do
      throw (IO.userError s!"compact replay changed {key}")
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

private def checkReference (blockedInput blocked : Json) : IO Unit := do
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
  expectField blocked "feasible" (.bool false)
  expectField blocked "outcome" (.str "blocked")
  for key in ["publication", "publication_error"] do
    if (blocked.getObjVal? key).isOk then throw (IO.userError s!"blocked result has {key}")
  expectField blocked "blocked" (Json.mkObj [("bundle", Json.arr #[.str "result", toJson 0]), ("slice", toJson 1)])
  let partialStates ← checkTrace blockedInput blocked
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
  expectField (← IO.ofExcept (run empty .compact)) "publication" pub

private def checkSpillPublication (result : Json) : IO Unit := do
  let rangeAt := fun (t : String) (i : Nat) =>
    let defn := Json.mkObj [("kind", .str "def"), ("position", toJson i),
      ("anchor", .arr #[.str "result", toJson i]), ("requirement", .str "any_location")]
    Json.mkObj [("type", .str t), ("occurrences", .arr #[defn])]
  let pub ← IO.ofExcept (result.getObjVal? "publication")
  expectField pub "occurrences" (← IO.ofExcept (Lean.Json.parse
    r#"[[["result",1],"xstack1"],[["result",2],"dstack1"],[["result",4],"tstack1"]]"#))
  let single ← withRanges (.arr #[rangeAt "gpr64_raw" 1])
  let action := fun (index : Nat) =>
    let place := Json.mkObj [("bundle", Json.arr #[.str "result", toJson 1]),
      ("slice", toJson 0), ("location", Json.mkObj [("spill", toJson index), ("size", toJson 8)])]
    Json.mkObj [("place", place)]
  let sparse ← IO.ofExcept (run (single.setObjVal! "actions" (.arr #[action 3, action 0])))
  let _ ← checkSteps (← IO.ofExcept (sparse.getObjVal? "assignment"))
    (← IO.ofExcept (sparse.getObjVal? "steps")) [false, true]
  -- Move the base to the displacement limit while still requesting slot zero.
  let cfg ← IO.ofExcept (single.getObjVal? "target")
  for (offset, fits) in [(2147483632, true), (2147483640, false)] do
    let cells := Json.arr #[Json.mkObj [("byte_offset", toJson offset), ("size", toJson 8)]]
    let problem := single.setObjVal! "target" (cfg.setObjVal! "fixed_cells" cells)
    for mode in [Mode.inspect, .compact] do
      let out ← IO.ofExcept (run (problem.setObjVal! "actions" (.arr #[action 0])) mode)
      unless (out.getObjVal? "publication").isOk == fits do throw (IO.userError "spill displacement")
      unless fits do expectField out "publication_error" (.str "frame_offset_overflow")
  for (ty, size) in [("gpr32_raw", 4), ("simd128", 16)] do
    let wide ← withRanges (.arr #[rangeAt ty 1])
    -- A register assignment of the same width still publishes.
    if (run wide (.search 10)).isOk then throw (IO.userError "search accepted unsupported width")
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

private def compactExpected (report : Json) : IO Json := do
  let mut final ← IO.ofExcept (report.getObjVal? "assignment")
  let mut accepted := #[]
  if let .ok (.arr steps) := report.getObjVal? "steps" then
    for step in steps do
      accepted := accepted.push (← IO.ofExcept (step.getObjVal? "accepted"))
      final ← IO.ofExcept (step.getObjVal? "assignment")
  let fields ← IO.ofExcept report.getObj?
  return .obj (((fields.erase "steps").insert "accepted" (.arr accepted)).insert "assignment" final)

def main : IO Unit := IO.FS.withTempDir fun temp => do
  let .ok p := Lean.Json.parse input >>= decodeProblem | throw (IO.userError "invalid fixture")
  checkActions
  checkWeights
  checkBundleOrder
  checkSummary p
  let runner := (← IO.appPath).withFileName "allocator_lean"
  let file := temp / "allocation problem.json"
  let invoke := fun args => IO.Process.output { cmd := runner.toString, args := args }
  let reject := fun args => do
    let output ← invoke args
    unless output.exitCode == 1 && output.stdout.isEmpty &&
        output.stderr.startsWith "allocator_lean: " do
      throw (IO.userError s!"expected failure for {args}")
  reject #[]
  reject #["--compact"]
  reject #["--reference"]
  reject #[file.toString]
  for text in ["{", "{}"] do
    IO.FS.writeFile file text
    reject #[file.toString]
  IO.FS.writeFile file input
  reject #[file.toString, file.toString]
  reject #["--unknown", file.toString]
  reject #["--search", file.toString]
  for badLimit in ["-1", "1.5", "abc"] do
    reject #["--search", badLimit, file.toString]
  let check := fun (name text golden : String) (args : Array String) => do
    IO.FS.writeFile file text
    let want ← IO.ofExcept (Lean.Json.parse golden)
    let output ← invoke (args.push file.toString)
    unless output.exitCode == 0 && output.stderr.isEmpty do
      throw (IO.userError s!"{name} failed: {output.stderr}")
    let actual ← IO.ofExcept (Lean.Json.parse output.stdout)
    unless actual == want do throw (IO.userError s!"{name} mismatch: {actual.compress}")
    return actual
  let checkCompact := fun (text : String) (report : Json) => do
    let want ← compactExpected report
    let _ ← check "compact" text want.compress #["--compact"]
    pure ()
  let initial ← check "packing" input expected #[]
  checkCompact input initial
  let plain ← IO.ofExcept (Lean.Json.parse input)
  checkCompact (plain.setObjVal! "actions" (.arr #[])).compress initial
  let fanout ← IO.ofExcept (Lean.Json.parse (include_str "fixtures/allocation-fanout.json"))
  let actions ← IO.ofExcept (fanout.getObjVal? "actions" >>= Json.getArr?)
  let splits := fanout.setObjVal! "actions" (.arr (actions.extract 0 3))
  checkCompact splits.compress (← IO.ofExcept (run splits))
  let _ ← check "reversed packing" (include_str "fixtures/allocation-reversed.json")
    (include_str "fixtures/allocation-reversed.expected.json") #[]
  let ref ← check "reference" input reference #["--reference"]
  let _ ← checkTrace (← IO.ofExcept (Lean.Json.parse input)) ref
  let blockedInput := include_str "fixtures/allocation-blocked.json"
  let searchText := include_str "fixtures/allocation-reload.json"
  let searchReport ← check "search" searchText
    (include_str "fixtures/allocation-reload.search.expected.json") #["--search", "100"]
  let best ← IO.ofExcept (searchReport.getObjVal? "best")
  let problem ← IO.ofExcept (Lean.Json.parse searchText)
  let _ ← checkTrace problem best
  -- Search validates supplied actions but starts from the initial assignment.
  let trace ← IO.ofExcept (best.getObjVal? "trace")
  unless (← IO.ofExcept (run (problem.setObjVal! "actions" trace) (.search 100))) == searchReport do
    throw (IO.userError "search applied the input trace")
  for (limit, found) in [(0, false), (4, true)] do
    let partialReport ← IO.ofExcept (run problem (.search limit))
    let stats ← IO.ofExcept (partialReport.getObjVal? "search")
    expectField stats "visited" (toJson limit)
    expectField stats "limit_reached" (.bool true)
    expectField partialReport "best" (if found then best else .null)
    expectField partialReport "reference" (← IO.ofExcept (searchReport.getObjVal? "reference"))
  let exhausted ← IO.ofExcept (Lean.Json.parse blockedInput >>= fun j => run j (.search 100))
  expectField exhausted "best" .null
  expectField exhausted "reference" .null
  expectField (← IO.ofExcept (exhausted.getObjVal? "search")) "limit_reached" (.bool false)
  let blockedReport ← check "blocked" blockedInput
    (include_str "fixtures/allocation-blocked.reference.expected.json") #["--reference"]
  checkReference (← IO.ofExcept (Lean.Json.parse blockedInput)) blockedReport
  checkSlices (← check "fanout" (include_str "fixtures/allocation-fanout.json")
    (include_str "fixtures/allocation-fanout.expected.json") #[])
  checkSpillPublication (← check "spill reuse" (include_str "fixtures/allocation-spill-reuse.json")
    (include_str "fixtures/allocation-spill-reuse.expected.json") #[])
  for (bad, golden) in [
      (include_str "fixtures/allocation-duplicate-anchor.json",
       include_str "fixtures/allocation-duplicate-anchor.expected.json"),
      (include_str "fixtures/allocation-unknown-bundle.json",
       include_str "fixtures/allocation-unknown-bundle.expected.json")] do
    let want ← IO.ofExcept (Lean.Json.parse golden)
    unless want == Json.mkObj [("decode_error", .bool true)] do
      throw (IO.userError "expected a decode error fixture")
    let j ← IO.ofExcept (Lean.Json.parse bad)
    for mode in [Mode.inspect, .reference] do
      if (run j mode).isOk then throw (IO.userError "accepted malformed fixture")
    IO.FS.writeFile file bad
    reject #[file.toString]
    reject #["--reference", file.toString]
    reject #["--search", "100", file.toString]
  IO.FS.writeFile file (input.replace r#""allocatable": [0, 1]"# r#""allocatable": []"#)
  let blocked ← invoke #[file.toString]
  let .ok result := Lean.Json.parse blocked.stdout | throw (IO.userError "infeasible input rejected")
  unless blocked.exitCode == 0 && blocked.stderr.isEmpty do throw (IO.userError blocked.stderr)
  expectField result "feasible" (.bool false)
  -- Malformed actions fail the whole CLI invocation, even after a valid step.
  for bad in [actionInput.replace r#""bundle": ["result", 0]"# r#""bundle": 0"#,
              actionInput.replace r#""x1""# r#""d1""#,
              actionInput.replace r#""slice": 1"# r#""slice": -1"#,
              actionInput.replace r#""transfer": 2"# r#""unexpected": 2"#,
              input.replace r#""version": 1"# r#""version": 1, "actions": null"#] do
    IO.FS.writeFile file bad
    reject #[file.toString]
    reject #["--compact", file.toString]
    reject #["--reference", file.toString]
    reject #["--search", "100", file.toString]
  let report ← check "eviction" actionInput (include_str "fixtures/allocation-actions.expected.json") #[]
  checkCompact actionInput report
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
