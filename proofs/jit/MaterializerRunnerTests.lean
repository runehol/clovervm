import CloverJIT.MaterializerDifferential.Runner

open CloverJIT.MaterializerDifferential

private def check (label input expected : String) : IO Unit := do
  let .ok expected := Lean.Json.parse expected | throw (IO.userError s!"{label}: invalid expectation")
  match Lean.Json.parse input >>= decodeFixture with
  | .error e => throw (IO.userError s!"{label}: {e}")
  | .ok fixture =>
    let actual := run fixture
    unless actual == expected do
      throw (IO.userError s!"{label}: expected {expected.compress}, got {actual.compress}")

private def fixture (blocks : String) := r#"{
  "version":1,
  "scratch":{"gpr":{"saved":0,"temporary":1},"simd":{"saved":0,"temporary":1}},
  "stack_slots":[{"kind":"outgoing_call_argument","offset":0},{"kind":"spill_slot","offset":-4}],
  "blocks":"# ++ blocks ++ "}"

def main : IO Unit := do
  let dir : System.FilePath := "../../tests/materializer_differential/fixtures"
  check "format example" (← IO.FS.readFile (dir / "example.json"))
    (← IO.FS.readFile (dir / "example.expected.json"))

  -- The first swap cancels only on the true arm. Both arms target the same block.
  check "exit and edge cancellation" (fixture r#"[
    {"id":9,"entry":[],"body":[],"terminator":{
      "id":1,"kind":"conditional_branch","before":[],"exit":[[["x3","x4"],["x4","x3"]]],
      "true":{"target":9,"transfers":[[["x3","x4"],["x4","x3"]]]},
      "false":{"target":9,"transfers":[]}}}]"#)
    r#"{"blocks":[
      {"id":9,"body":[],"terminator":{"id":1,"kind":"conditional_branch","true":9,"false":[9,"false"]}},
      {"id":[9,"false"],"body":[["mov","xsaved","x3"],["mov","x3","x4"],["mov","x4","xsaved"]],
       "terminator":{"kind":"unconditional_branch","target":9}}]}"#

  check "stack cycles and original order" (fixture r#"[
    {"id":7,"entry":[[["xstack0","xstack1"],["xstack1","xstack0"]]],"body":[],
     "terminator":{"id":5,"kind":"unconditional_branch","before":[[["v2","v3"]]],
       "exit":[],"target":2,"transfers":[[["vstack0","vstack1"],["vstack1","vstack0"]]]}},
    {"id":2,"entry":[],"body":[],"terminator":{"kind":"terminal","id":6,"before":[]}}]"#)
    r#"{"blocks":[
      {"id":7,"body":[["load","xsaved","xstack0"],["load","xtemporary","xstack1"],
                      ["store","xstack0","xtemporary"],["store","xstack1","xsaved"],["mov","v2","v3"]],
       "terminator":{"id":5,"kind":"unconditional_branch","target":[7,"unconditional"]}},
      {"id":2,"body":[],"terminator":{"kind":"terminal","id":6}},
      {"id":[7,"unconditional"],"body":[["load","vsaved","vstack0"],["load","vtemporary","vstack1"],
                                       ["store","vstack0","vtemporary"],["store","vstack1","vsaved"]],
       "terminator":{"kind":"unconditional_branch","target":2}}]}"#

  check "both helpers in arm order" (fixture r#"[
    {"id":0,"entry":[],"body":[{"id":4,"before":[]}],"terminator":{
      "id":3,"kind":"conditional_branch","before":[],"exit":[],
      "true":{"target":0,"transfers":[[["v4","v3"],["x5","x4"]]]},
      "false":{"target":0,"transfers":[[["x6","x7"]]]}}}]"#)
    r#"{"blocks":[
      {"id":0,"body":[["original",4]],
       "terminator":{"kind":"conditional_branch","id":3,"true":[0,"true"],"false":[0,"false"]}},
      {"id":[0,"true"],"body":[["mov","x5","x4"],["mov","v4","v3"]],
       "terminator":{"kind":"unconditional_branch","target":0}},
      {"id":[0,"false"],"body":[["mov","x6","x7"]],
       "terminator":{"kind":"unconditional_branch","target":0}}]}"#
  IO.println "Materializer runner tests passed"
