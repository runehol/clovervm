import CloverJIT.MaterializerDifferential.Runner

open CloverJIT.MaterializerDifferential

def main (args : List String) : IO UInt32 := do
  try
    let [file] := args | throw (IO.userError "expected one input fixture file")
    let input ← IO.FS.readFile file
    match Lean.Json.parse input >>= decodeFixture with
    | .error message => throw (IO.userError message)
    | .ok fixture =>
      IO.println (run fixture).compress
      return 0
  catch e =>
    IO.eprintln s!"materializer_lean: {e}"
    return 1
