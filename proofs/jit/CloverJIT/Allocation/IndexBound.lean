import CloverJIT.Allocation.Packing

namespace CloverJIT.Allocation

variable {T : Target}

/-- Capacity required for append-only slice IDs, counting overlapping ranges separately. -/
def LiveRangeScan.indexBound (scan : LiveRangeScan T) : Nat :=
  (scan.liveRanges.map fun r =>
    2 * r.occurrences.length + (PackingBundle.interval r).length).sum

end CloverJIT.Allocation
