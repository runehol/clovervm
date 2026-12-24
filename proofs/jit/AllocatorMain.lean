import CloverJIT.AllocationDifferential.Runner

open CloverJIT.AllocationDifferential

def main (args : List String) : IO UInt32 := do
  try
    let [file] := args | throw (IO.userError "expected one input fixture file")
    let input ← IO.FS.readFile file
    match Lean.Json.parse input >>= run with
    | .error message => throw (IO.userError message)
    | .ok result =>
      IO.println result.compress
      return 0
  catch e =>
    IO.eprintln s!"allocator_lean: {e}"
    return 1
