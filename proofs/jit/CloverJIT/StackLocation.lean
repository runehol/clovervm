namespace CloverJIT

/-- A displacement is relative to its target-defined stack area. -/
structure StackLocation (Area : Type) where
  area : Area
  byteOffset : Int
  deriving DecidableEq, Hashable

end CloverJIT
