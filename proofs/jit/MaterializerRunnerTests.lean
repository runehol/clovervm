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
  "version":3,
  "scratch":{"gpr":{"saved":0,"temporary":1},"simd":{"saved":0,"temporary":1}},
  "stack_slots":[{"kind":"outgoing_call_argument","byte_offset":0},{"kind":"spill_slot","byte_offset":-32}],
  "blocks":"# ++ blocks ++ "}"

def main : IO Unit := do
  let dir : System.FilePath := "fixtures"
  for name in ["example", "mixed-cycle", "widths"] do
    check name (← IO.FS.readFile (dir / s!"{name}.json"))
      (← IO.FS.readFile (dir / s!"{name}.expected.json"))

  -- Read a tagged root before reusing the same cell for an untagged value.
  check "tagged spill reuse" (fixture r#"[
    {"id":0,"entry":[[["xstack0","x3"],["t2","tstack0"]]],"body":[],
     "terminator":{"kind":"terminal","id":1,"before":[]}}]"#)
    r#"{"blocks":[{"id":0,"body":[["load","t2","tstack0"],["store","xstack0","x3"]],
      "terminator":{"kind":"terminal","id":1}}]}"#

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

  -- Entry and before form one sequence. The SIMD move is ready before the stack cycle.
  check "stack cycles and original order" (fixture r#"[
    {"id":7,"entry":[[["xstack0","xstack1"],["xstack1","xstack0"]]],"body":[],
     "terminator":{"id":5,"kind":"unconditional_branch","before":[[["d2","d3"]]],
       "exit":[],"target":2,"transfers":[[["dstack0","dstack1"],["dstack1","dstack0"]]]}},
    {"id":2,"entry":[],"body":[],"terminator":{"kind":"terminal","id":6,"before":[]}}]"#)
    r#"{"blocks":[
      {"id":7,"body":[["mov","d2","d3"],["load","xsaved","xstack0"],["load","xtemporary","xstack1"],
                      ["store","xstack0","xtemporary"],["store","xstack1","xsaved"]],
       "terminator":{"id":5,"kind":"unconditional_branch","target":[7,"unconditional"]}},
      {"id":2,"body":[],"terminator":{"kind":"terminal","id":6}},
      {"id":[7,"unconditional"],"body":[["load","dsaved","dstack0"],["load","dtemporary","dstack1"],
                                       ["store","dstack0","dtemporary"],["store","dstack1","dsaved"]],
       "terminator":{"kind":"unconditional_branch","target":2}}]}"#

  check "both helpers in arm order" (fixture r#"[
    {"id":0,"entry":[],"body":[{"id":4,"before":[]}],"terminator":{
      "id":3,"kind":"conditional_branch","before":[],"exit":[],
      "true":{"target":0,"transfers":[[["d4","d3"],["x5","x4"]]]},
      "false":{"target":0,"transfers":[[["x6","x7"]]]}}}]"#)
    r#"{"blocks":[
      {"id":0,"body":[["original",4]],
       "terminator":{"kind":"conditional_branch","id":3,"true":[0,"true"],"false":[0,"false"]}},
      {"id":[0,"true"],"body":[["mov","d4","d3"],["mov","x5","x4"]],
       "terminator":{"kind":"unconditional_branch","target":0}},
      {"id":[0,"false"],"body":[["mov","x6","x7"]],
       "terminator":{"kind":"unconditional_branch","target":0}}]}"#
  IO.println "Materializer runner tests passed"
