import CloverJIT.AllocationDifferential.Runner

open CloverJIT.AllocationDifferential

def main (args : List String) : IO UInt32 := do
  try
    let (mode, file) ← match args with
      | ["--compact", file] => pure (Mode.compact, file)
      | ["--reference", file] => pure (Mode.reference, file)
      | ["--search", budget, file] => do
        let some limit := budget.toNat?
          | throw (IO.userError "expected a nonnegative integer search limit")
        pure (Mode.search limit, file)
      | [file] => do
        if file.startsWith "--" then throw (IO.userError "expected an input fixture file")
        pure (Mode.inspect, file)
      | _ => throw (IO.userError "usage: allocator_lean [--compact | --reference | --search LIMIT] FILE")
    let input ← IO.FS.readFile file
    match Lean.Json.parse input >>= (fun j => run j mode) with
    | .error message => throw (IO.userError message)
    | .ok result =>
      IO.println result.compress
      return 0
  catch e =>
    IO.eprintln s!"allocator_lean: {e}"
    return 1
