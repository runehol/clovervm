import CloverJIT.AllocationDifferential.Runner

open Lean (Json toJson)
open CloverJIT Allocation AllocationDifferential MaterializerDifferential

private def input := include_str "fixtures/allocation.json"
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

private def checkSlices (p : Problem) : IO Unit := do
  let os := [⟨1, .defn, .result ⟨0⟩, .anyLocation, false⟩, occ (.fixedLocation (.reg 0)),
    { occ .anyRegister with anchor := .operand ⟨1⟩ 1 }]
  let bs : Array (Bundle target) := #[⟨.gpr64, os⟩]
  let s : Assignment bs := ⟨fun _ => [
    ⟨0, 1, none, some (.spill ⟨8, 3⟩)⟩,
    ⟨1, 2, some 4, some (.physical (.reg 0))⟩,
    ⟨2, 3, some 4, some (.physical (.reg 1))⟩]⟩
  let .arr #[.arr #[source, x, y]] := inspectAssignment p s
    | throw (IO.userError "wrong assignment shape")
  expectField source "outgoing" (toJson 4)
  expectField source "location" (Json.mkObj [("spill", toJson 3), ("size", toJson 8)])
  expectField x "requirement" (.str "x0")
  expectField x "rank" (toJson 3)
  expectField y "location" (.str "x1")
  for dest in [x, y] do
    expectField dest "incoming" (toJson 4)
    expectField dest "outgoing" .null

def main : IO Unit := IO.FS.withTempDir fun temp => do
  let .ok p := Lean.Json.parse input >>= decodeProblem | throw (IO.userError "invalid fixture")
  checkSummary p
  checkSlices p
  let runner := (← IO.appPath).withFileName "allocator_lean"
  let file := temp / "allocation problem.json"
  let invoke := fun args => IO.Process.output { cmd := runner.toString, args := args }
  let reject := fun args => do
    let output ← invoke args
    unless output.exitCode == 1 && output.stdout.isEmpty &&
        output.stderr.startsWith "allocator_lean: " do
      throw (IO.userError s!"expected failure for {args}")
  reject #[]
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
  IO.FS.writeFile file (input.replace r#""allocatable": [0, 1]"# r#""allocatable": []"#)
  let blocked ← invoke #[file.toString]
  let .ok result := Lean.Json.parse blocked.stdout | throw (IO.userError "infeasible input rejected")
  unless blocked.exitCode == 0 && blocked.stderr.isEmpty do throw (IO.userError blocked.stderr)
  expectField result "feasible" (.bool false)
  IO.println "Allocator runner tests passed"
