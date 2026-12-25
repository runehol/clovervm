import CloverJIT.AllocationDifferential.FrameLayout

namespace CloverJIT.AllocationDifferential.Examples

open Allocation MaterializerDifferential

private def cfg : Config where
  registers := fun _ => ⟨[0], 16, 17⟩
  fixedCells := [⟨16, 4⟩, ⟨-16, 16⟩]

example : cfg.Valid := by decide
#guard spillBase { cfg with fixedCells := [] } == 0
#guard spillBase { cfg with fixedCells := [⟨-32, 8⟩] } == 0
#guard spillBase { cfg with fixedCells := [⟨-4, 8⟩] } == 8
#guard spillBase { cfg with fixedCells := [⟨0, 16⟩] } == 16
#guard spillBase cfg == 24
#guard (frameLayout cfg .gpr64Raw ⟨8, 0⟩).index == 2
#guard (frameLayout cfg .gpr64Tagged ⟨8, 3⟩).byteOffset == 48
#guard (frameLayout cfg .simd64 ⟨8, 4⟩).byteOffset == 56

private def bundle (t : target.AllocationType) (p : Nat) : Bundle target :=
  ⟨t, [⟨p, .defn, .result ⟨p⟩, .anyLocation, false⟩]⟩

-- All three types can reuse the same slot over disjoint lifetimes.
private def reuse : Assignment #[bundle .gpr64Raw 1, bundle .gpr64Tagged 2, bundle .simd64 4] :=
  ⟨fun _ => [⟨0, 1, none, some (.spill ⟨8, 0⟩)⟩]⟩

example : reuse.Valid (machine cfg) := by decide
example : FrameLayoutLaws (machine cfg) reuse (frameLayout cfg) :=
  frameLayoutLaws (by decide) (by decide)
#guard target.stackStorage (frameLayout cfg .gpr64Raw ⟨8, 0⟩) ==
  target.stackStorage (frameLayout cfg .simd64 ⟨8, 0⟩)

private def single (t : target.AllocationType) (loc : Location target t) :
    Assignment #[bundle t 1] :=
  ⟨fun i => by
    match i with
    | ⟨0, _⟩ => exact [⟨0, 1, none, some loc⟩]
    | ⟨n+1, h⟩ => exact False.elim (by change n + 1 < 1 at h; omega)⟩

example : EightByteSpills (single .simd128 (.physical (.reg 0))) := by decide
example : ¬ EightByteSpills (single .simd128 (.spill ⟨16, 0⟩)) := by decide
example : ¬ EightByteSpills (single .gpr32Raw (.spill ⟨4, 0⟩)) := by decide

end CloverJIT.AllocationDifferential.Examples
