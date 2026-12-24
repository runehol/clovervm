import CloverJIT.Allocation.Place

namespace CloverJIT.Allocation

structure FrequencyEntry where
  start : Position
  frequency : Nat

abbrev Frequencies := Array FrequencyEntry

namespace Frequencies

def ofLoopDepth (depth : Nat) : Nat := 10 ^ min depth 9

/-- Binary search for the last start at or before p. Keep the best
    frequency seen so far, defaulting to depth zero before any entry. -/
def lookup (fs : Frequencies) (p : Position) : Nat :=
  go 0 fs.size 1 (Nat.le_refl _)
where
  go (lo hi best : Nat) (bound : hi ≤ fs.size) : Nat :=
    if nonempty : lo < hi then
      let mid := (lo + hi) / 2
      have h : mid < hi := by omega
      let e := fs[mid]'(Nat.lt_of_lt_of_le h bound)
      if e.start ≤ p then go (mid + 1) hi e.frequency bound
      else go lo mid best (Nat.le_trans (Nat.le_of_lt h) bound)
    else best
  termination_by hi - lo
  decreasing_by all_goals omega

/-- Direct reference calculation for comparison with C++ prefix sums.
    Only physical intervals contribute length. Nat keeps the scaled sum exact. -/
def weight (fs : Frequencies) {T : Target} : Weight T := fun os coverage =>
  let benefit := os.foldl (fun n o =>
    if o.benefitsFromRegister then n + fs.lookup o.position else n) 0
  let length := coverage.foldl (fun n i => n + i.length) 0
  min (2^64 - 1) (1024 * benefit / length)

end Frequencies
end CloverJIT.Allocation
