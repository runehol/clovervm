import Lean.Data.Json

def main : IO Unit := IO.FS.withTempDir fun temp => do
  let runner := (← IO.appPath).withFileName "materializer_lean"
  let fixtures : System.FilePath := "fixtures"
  let file := temp / "input fixture.json"
  let run := fun args => IO.Process.output { cmd := runner.toString, args := args }
  let reject := fun args => do
    let output ← run args
    unless output.exitCode == 1 && output.stdout.isEmpty &&
        output.stderr.startsWith "materializer_lean: " do
      throw (IO.userError s!"expected CLI failure for {args}: {output.stderr}")
  reject #[]
  reject #[file.toString]
  for text in ["{", "{}", "null"] do
    IO.FS.writeFile file text
    reject #[file.toString]
  let input ← IO.FS.readFile (fixtures / "example.json")
  let .ok fixture := Lean.Json.parse input | throw (IO.userError "invalid input fixture")
  IO.FS.writeFile file (fixture.setObjVal! "version" (Lean.toJson 1)).compress
  reject #[file.toString]
  IO.FS.writeFile file input
  reject #[file.toString, file.toString]
  let output ← run #[file.toString]
  let .ok expected := Lean.Json.parse (← IO.FS.readFile (fixtures / "example.expected.json"))
    | throw (IO.userError "invalid expected result")
  let .ok actual := Lean.Json.parse output.stdout
    | throw (IO.userError s!"invalid CLI output: {output.stderr}")
  unless output.exitCode == 0 && output.stderr.isEmpty && actual == expected do
    throw (IO.userError "CLI result mismatch")
  IO.println "Materializer CLI tests passed"
