import CloverJIT.MaterializerDifferential.Format

open CloverJIT.MaterializerDifferential

private def input := r#"{
  "version":1,
  "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
  "stack_slots":[{"kind":"spill_slot","offset":-1},{"kind":"incoming_parameter","offset":2}],
  "blocks":[{"id":8,"entry":[[["x1","xstack0"]]],"body":[],
    "terminator":{"kind":"conditional_branch","id":8,"before":[[["x2","x1"]]],
      "exit":[],"true":{"target":8,"transfers":[[["vstack0","v0"]]]},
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

def main : IO Unit := do
  -- Same slot used by different classes after a branch and on opposite arms.
  check input none
  let reject := fun old new msg => check (input.replace old new) (some msg)
  reject "\"version\":1" "\"version\":2" "unsupported version"
  reject "\"version\":1" "\"version\":true" "version"
  reject "\"entry\":" "\"other\":" "missing field"
  reject "\"body\":[]" "\"body\":[],\"extra\":1" "unexpected field"
  reject "\"id\":8" "\"id\":-1" "id"
  reject "\"id\":8" "\"id\":1.5" "id"
  reject "\"target\":8" "\"target\":0" "unknown target"
  reject "conditional_branch" "branch" "unknown terminator"
  reject "temporary\":17" "temporary\":16" "distinct scratch"
  reject "saved\":30" "saved\":64" "distinct scratch"
  reject "incoming_parameter" "bad" "unknown stack kind"
  reject "offset\":2" "offset\":-1" "duplicate stack offset"
  reject "offset\":2" "offset\":2147483648" "outside int32"
  reject "offset\":-1" "offset\":-2147483649" "outside int32"
  reject r#"["x2","x1"]"# r#"["xstack0","xstack1"],["xstack0","x2"]"# "duplicate destination"
  reject "xstack0" "xstack2" "unknown stack slot"
  reject "xstack0" "xstack00" "noncanonical"
  reject "v0" "v01" "noncanonical"
  reject "v0" "vsaved" "invalid location"
  reject "x1" "x64" "out of range"
  reject "x2" "x16" "reserved scratch"
  reject "v0" "v31" "reserved scratch"
  reject "x2" "v2" "wrong register class"
  reject "v0" "xstack1" "wrong register class"
  reject "x2" "z2" "wrong register class"
  reject r#"["x2","x1"]"# r#"["x2"]"# "destination, source"
  reject r#"["x2","x1"]"# r#"["x2","x1"],["x2","x1"]"# "duplicate destination"
  reject r#"["x2","x1"]"# r#"["v1","vstack0"]"# "conflicting classes"
  reject r#""exit":[]"# r#""exit":[[["xstack0","x3"]]]"# "conflicting classes"
  reject r#""exit":[]"# r#""exit":[[["v1","vstack0"]]]"# "conflicting classes"
  reject r#""body":[]"# r#""body":[{"id":8,"before":[]}]"# "duplicate instruction"
  reject r#""body":[]"# r#""body":[{"id":9,"before":[[["vstack0","v2"]]]}]"# "conflicting classes"
  let more := r#"{"id":8,"entry":[],"body":[],"terminator":{"kind":"terminal","id":9,"before":[]}},"#
  reject "\"blocks\":[" ("\"blocks\":[" ++ more) "duplicate block"
  let sameId := r#"{"id":7,"entry":[],"body":[],"terminator":{"kind":"terminal","id":8,"before":[]}},"#
  reject "\"blocks\":[" ("\"blocks\":[" ++ sameId) "duplicate instruction"
  let header := (input.splitOn "\"blocks\":").headD ""
  check (header ++ "\"blocks\":[]}") (some "at least one block")
  -- Identities, repeated sources, empty phases and repeated destinations across phases.
  check (input.replace r#"[[["x2","x1"]]]"# r#"[[["x2","x2"],["x3","x2"]],[],[["x2","x1"]]]"#) none
  check (input.replace "offset\":2" "offset\":2147483647" |>.replace "offset\":-1" "offset\":-2147483648") none
  IO.println "Materializer format tests passed"
