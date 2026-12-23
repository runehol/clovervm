import CloverJIT.Allocation.Ownership
import CloverJIT.Allocation.AssignmentProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open TransferExamples

private def sl (i j : Nat) (incoming : Option Position := none) : Slice target .gpr64 :=
  ⟨i, j, incoming, none⟩

-- The same boundary feeds both operands. The middle slice never becomes a source.
private abbrev operands : Bundle target := ⟨.gpr64, [param, input, repeated]⟩
private def fanout := [sl 0 1, sl 1 2 (some 2), sl 2 3 (some 2)]
example : ValidPartition operands fanout := by decide
example : (Slice.withOutgoing fanout).map Prod.snd = [some 2, none, none] := by decide
example : ¬ ValidPartition operands [sl 0 1, sl 1 3] := by decide
example : ¬ ValidPartition operands [sl 0 1, sl 1 3 (some 0)] := by decide
example : ¬ ValidPartition operands [sl 0 1, sl 1 3 (some 4)] := by decide
example : ¬ ValidPartition operands [sl 0 1, sl 2 3 (some 2)] := by decide
example : ¬ ValidPartition operands [sl 0 2, sl 1 3 (some 2)] := by decide

-- The empty middle slice carries the value between two distinct points.
private abbrev gapBundle : Bundle target := ⟨.gpr64, [param, argument 0]⟩
private def bridge := [sl 0 1, sl 1 1 (some 2), sl 1 2 (some 6)]
example : ValidPartition gapBundle bridge := by decide
example : ¬ ValidPartition gapBundle [sl 0 1, sl 1 2 (some 3)] := by decide
example : ¬ ValidPartition gapBundle [sl 0 1] := by decide
example : ¬ ValidPartition gapBundle [sl 0 2 (some 0)] := by decide
example : (Slice.withOutgoing bridge).map Prod.snd = [some 2, some 6, none] := by decide
example : ¬ ValidPartition gapBundle [sl 0 1, sl 1 1 (some 2), sl 1 2 (some 2)] := by decide
example : ¬ ValidPartition gapBundle [sl 0 1, sl 1 1 (some 6), sl 1 2 (some 4)] := by decide
example : ¬ ValidPartition gapBundle [sl 0 2, sl 2 2 (some 6)] := by decide

-- An independent definition has no incoming transfer.
private abbrev groups : Bundle target := ⟨.gpr64, [param, input, result]⟩
example : ValidPartition groups [sl 0 2, sl 2 3] := by decide
example : ¬ ValidPartition groups [sl 0 2, sl 2 3 (some 2)] := by decide

-- Compose the two stages on an actual merged bundle.
private def scan : LiveRangeScan target :=
  ⟨[range [param, input], range [result]], [.sameAsInput input.anchor result.anchor]⟩
private def packed := pack scan (scan.connections.map Connection.request)

example : (Assignment.initial packed).Partitioned :=
  Assignment.initial_partitioned (pack_correct machine scan (by decide) _).valid

private def initialBounds (bs : Array (Bundle target)) :=
  (List.finRange bs.size).map fun i =>
    ((Assignment.initial bs).slices i).map fun s => (s.beginIdx, s.endIdx)

#guard initialBounds packed == [[(0, 3)]]
#guard initialBounds (pack scan []) == [[(0, 2)], [(0, 1)]]
#guard initialBounds #[] == []

-- Packing changes owners without changing the anchors of the two definitions.
#guard if h : 0 < packed.size then
  let s := Assignment.initial packed
  decide (s.Owns ⟨⟨0, h⟩, 0⟩ param.anchor ∧ s.Owns ⟨⟨0, h⟩, 0⟩ result.anchor)
else false
example : (Assignment.initial (pack scan [])).Owns ⟨⟨1, by decide⟩, 0⟩ result.anchor := by decide
example : ¬ (Assignment.initial (pack scan [])).Owns ⟨⟨0, by decide⟩, 0⟩ result.anchor := by decide

end CloverJIT.Allocation.Examples
