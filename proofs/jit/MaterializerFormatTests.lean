import CloverJIT.MaterializerDifferential.Format

open CloverJIT.MaterializerDifferential

private def input := r#"{
  "version":3,
  "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
  "stack_slots":[{"kind":"spill_slot","byte_offset":-8},{"kind":"incoming_parameter","byte_offset":16}],
  "blocks":[{"id":8,"entry":[[["x1","xstack0"]]],"body":[],
    "terminator":{"kind":"conditional_branch","id":8,"before":[[["x2","x1"]]],
      "exit":[],"true":{"target":8,"transfers":[[["dstack0","d0"]]]},
      "false":{"target":8,"transfers":[[["x0","xstack0"]]]}}}]
}"#

-- Only change syntactically valid JSON. A parser error must not satisfy a
-- negative test for a fixture rule.
private def check (text : String) (expectedError : Option String) : IO Unit := do
  let .ok json := Lean.Json.parse text | throw (IO.userError s!"invalid test JSON: {text}")
  match decodeFixture json, expectedError with
  | .ok _, none => pure ()
  | .ok _, some msg => throw (IO.userError s!"expected {msg}: {text}")
  | .error e, some msg =>
    unless e.contains msg do throw (IO.userError s!"expected {msg}, got {e}: {text}")
  | .error e, none => throw (IO.userError s!"{e}: {text}")

-- Inspect the accesses themselves. Storage equality alone cannot detect a
-- decoder that rewrites one slot index to another at the same offset.
private def checkDistinctAreas (sameOffset : String) : IO Unit := do
  let text := sameOffset.replace r#"["x1","xstack0"]"#
    r#"["xstack1","x3"],["d0","dstack0"],["w4","w5"],["q2","q3"]"#
  let .ok fixture := Lean.Json.parse text >>= decodeFixture
    | throw (IO.userError "mixed area fixture rejected")
  let [(_, block)] := fixture.blocks | throw (IO.userError "expected one block")
  let [phase] := block.entry | throw (IO.userError "expected one entry phase")
  let [store, load, narrow, wide] := phase.assignments
    | throw (IO.userError "expected four transfers")
  unless [store.ty, load.ty, narrow.ty, wide.ty] == [.gpr64Raw, .simd64, .gpr32Raw, .simd128] do
    throw (IO.userError "mixed allocation types reordered")
  let .stack dst := store.dst | throw (IO.userError "expected stack destination")
  let .stack src := load.src | throw (IO.userError "expected stack source")
  unless dst.index == 1 && src.index == 0 && store.dst.storage == .stack ⟨.incomingParameter, -8⟩ 8 &&
      load.src.storage == .stack ⟨.spillSlot, -8⟩ 8 do
    throw (IO.userError "lost slot identity or resolved extent")

def main : IO Unit := do
  -- Same slot used by different classes after a branch and on opposite arms.
  check input none
  let reject := fun old new msg => check (input.replace old new) (some msg)
  reject "\"version\":3" "\"version\":2" "unsupported version"
  reject "\"version\":3" "\"version\":true" "version"
  reject "\"entry\":" "\"other\":" "missing field"
  reject "\"body\":[]" "\"body\":[],\"extra\":1" "unexpected field"
  reject "\"id\":8" "\"id\":-1" "id"
  reject "\"id\":8" "\"id\":1.5" "id"
  reject "\"target\":8" "\"target\":0" "unknown target"
  reject "conditional_branch" "branch" "unknown terminator"
  reject "temporary\":17" "temporary\":16" "distinct scratch"
  reject "saved\":30" "saved\":64" "distinct scratch"
  reject "incoming_parameter" "bad" "unknown stack kind"
  let sameOffset := input.replace r#""byte_offset":16"# r#""byte_offset":-8"#
  check sameOffset none
  checkDistinctAreas sameOffset
  check (sameOffset.replace "incoming_parameter" "spill_slot") (some "duplicate stack slot")
  reject "byte_offset\":16" "byte_offset\":2147483648" "outside int32"
  reject "byte_offset\":-8" "byte_offset\":-2147483649" "outside int32"
  reject r#"["x2","x1"]"# r#"["xstack0","xstack1"],["xstack0","x2"]"# "duplicate destination"
  reject "xstack0" "xstack2" "unknown stack slot"
  reject "xstack0" "xstack00" "noncanonical"
  reject "d0" "d01" "noncanonical"
  reject "d0" "dsaved" "invalid location"
  reject "x1" "x64" "out of range"
  reject "x2" "x16" "reserved scratch"
  reject "d0" "d31" "reserved scratch"
  reject "x2" "t2" "wrong allocation type"
  reject r#"["x2","x1"]"# r#"["t2","t16"]"# "reserved scratch"
  reject r#"["x2","x1"]"# r#"["t2","t3"],["x2","x1"]"# "duplicate destination"
  reject "x2" "v2" "unknown allocation type"
  reject "x2" "d2" "wrong allocation type"
  reject "x2" "w2" "wrong allocation type"
  reject "d0" "v0" "wrong allocation type"
  reject "d0" "q0" "wrong allocation type"
  reject "d0" "xstack1" "wrong allocation type"
  reject "x2" "z2" "unknown allocation type"
  reject r#"["x2","x1"]"# r#"["x2"]"# "destination, source"
  reject r#"["x2","x1"]"# r#"["x2","x1"],["x2","x1"]"# "duplicate destination"
  reject r#"["x2","x1"]"# r#"["d1","dstack0"]"# "inconsistent allocation types"
  -- A write may change the type of a slot. A subsequent read must agree.
  check (input.replace r#""exit":[]"# r#""exit":[[["xstack0","x3"]]]"#) none
  reject r#""exit":[]"# r#""exit":[[["dstack0","d3"]]]"# "inconsistent allocation types"
  reject r#""exit":[]"# r#""exit":[[["d1","dstack0"]]]"# "inconsistent allocation types"
  reject r#""body":[]"# r#""body":[{"id":8,"before":[]}]"# "duplicate instruction"
  reject r#""body":[]"# r#""body":[{"id":9,"before":[[["d2","dstack0"]]]}]"# "inconsistent allocation types"
  -- Width sameOffset reserve the same registers and compete for destinations.
  let pair := r#"["x2","x1"]"#
  reject pair r#"["w16","w3"]"# "reserved scratch"
  reject pair r#"["q1","q30"]"# "reserved scratch"
  reject pair r#"["x2","x3"],["w2","w4"]"# "duplicate destination"
  reject pair r#"["d2","d3"],["q2","q4"]"# "duplicate destination"
  reject pair r#"["w2","w1"]"# "inconsistent allocation types"
  reject pair r#"["x2","x3"],["w4","w3"]"# "inconsistent allocation types"
  -- All reads see the incoming widths, even when a cycle changes them.
  check (input.replace r#"["x1","xstack0"]"# r#"["x1","x2"],["w2","w1"]"#) none
  check (input.replace pair r#"["q1","q2"],["d2","d1"]"#) none
  reject pair r#"["w2","wstack0"]"# "partially overlapping"
  check (sameOffset.replace pair r#"["xstack0","x1"],["dstack1","d1"]"#) none
  check (sameOffset.replace pair r#"["d2","dstack1"]"#) none
  let sameArea := input.replace "incoming_parameter" "spill_slot"
  let partialCells := sameArea.replace r#""byte_offset":16"# r#""byte_offset":-4"#
  check (partialCells.replace pair r#"["x2","xstack1"]"#) (some "partially overlapping")
  check (partialCells.replace r#""exit":[]"# r#""exit":[[["x2","xstack1"]]]"#)
    (some "partially overlapping")
  check (partialCells.replace r#"["x0","xstack0"]"# r#"["x0","xstack1"]"#) none
  -- A q access at -8 spans 16 bytes. A second cell at +8 is adjacent.
  let wide := sameArea.replace r#"["x1","xstack0"]"# r#"["q1","qstack0"]"#
    |>.replace pair r#"["x2","xstack1"]"#
  check (wide.replace r#""byte_offset":16"# r#""byte_offset":0"#) (some "partially overlapping")
  check (wide.replace r#""byte_offset":16"# r#""byte_offset":8"#) none
  reject r#""exit":[]"# r#""exit":[[["q1","qstack0"]]]"# "partially overlapping"
  -- An opaque instruction separates the overlapping extents.
  check (input.replace r#""body":[]"# r#""body":[{"id":9,"before":[]}]"#
    |>.replace pair r#"["w2","wstack0"]"#) none
  let more := r#"{"id":8,"entry":[],"body":[],"terminator":{"kind":"terminal","id":9,"before":[]}},"#
  reject "\"blocks\":[" ("\"blocks\":[" ++ more) "duplicate block"
  let sameId := r#"{"id":7,"entry":[],"body":[],"terminator":{"kind":"terminal","id":8,"before":[]}},"#
  reject "\"blocks\":[" ("\"blocks\":[" ++ sameId) "duplicate instruction"
  let header := (input.splitOn "\"blocks\":").headD ""
  check (header ++ "\"blocks\":[]}") (some "at least one block")
  -- Identities, repeated sources, empty phases and repeated destinations across phases.
  check (input.replace r#"[[["x2","x1"]]]"# r#"[[["x2","x2"],["x3","x2"]],[],[["x2","x1"]]]"#) none
  check (input.replace "byte_offset\":16" "byte_offset\":2147483647" |>.replace "byte_offset\":-8" "byte_offset\":-2147483648") none
  IO.println "Materializer format tests passed"
