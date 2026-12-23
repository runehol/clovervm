import CloverJIT.Allocation.PackingProofs
import CloverJIT.Allocation.ProblemExamples

namespace CloverJIT.Allocation.Examples

open AArch64 TransferExamples

private def packedAnchors (s : LiveRangeScan target) (requests : List MergeRequest) :=
  (pack s requests).toList.map fun b => b.occurrences.map (·.anchor)

-- A dying Early input and a Late result touch. Keeping the old value
-- live until the edge instead prevents the same merge.
private def touching : LiveRangeScan target :=
  { destructive with liveRanges := [range [param, input], range [result]] }

private def reuse := destructive.connections.map Connection.request

example : WellFormed machine touching := by decide
#guard packedAnchors touching [] == [[param.anchor, input.anchor], [result.anchor]]
#guard packedAnchors touching reuse == [[param.anchor, input.anchor, result.anchor]]
#guard packedAnchors touching (reuse ++ reuse) == packedAnchors touching reuse
#guard packedAnchors destructive reuse == packedAnchors destructive []

-- The outer intervals touch neither end of the middle group. The second
-- request names an occurrence whose original owner has already merged.
private def middle : Occ := ⟨5, .defn, .result ⟨2⟩, .anyRegister, true⟩
private def lastDef : Occ := ⟨9, .defn, .result ⟨3⟩, .anyRegister, true⟩
private def gap : LiveRangeScan target :=
  ⟨[range [param, input, repeated], range [middle], range [lastDef]], []⟩
private def outer : MergeRequest := ⟨lastDef.anchor, param.anchor⟩
private def insertMiddle : MergeRequest := ⟨input.anchor, middle.anchor⟩

example : WellFormed machine gap := by decide
#guard packedAnchors gap [outer, insertMiddle] ==
    [[param.anchor, input.anchor, repeated.anchor, middle.anchor, lastDef.anchor]]
#guard packedAnchors gap [insertMiddle, outer] ==
    packedAnchors gap [outer, insertMiddle]
example : PackingCorrect machine gap (pack gap [outer, insertMiddle]) :=
  pack_correct machine gap (by decide) _

-- A merge can fail even when the occupied positions of the occurrences
-- themselves are disjoint. The first range spans the interval between reads.
private def through : LiveRangeScan target :=
  ⟨[range [param, input, argument 0], range [middle]], []⟩
#guard packedAnchors through [insertMiddle] == packedAnchors through []

-- A backedge refers to an earlier parameter. Both arms name the same
-- pair of ranges. With overlap, both requests fail and the connections
-- still identify the argument and parameter anchors for publication.
private def backedge : LiveRangeScan target :=
  ⟨[range [param, input], range [result, argument 0, argument 1]],
   [edge 0, edge 1]⟩
example : WellFormed machine backedge := by decide
#guard packedAnchors backedge (backedge.connections.map Connection.request) ==
    [[param.anchor, input.anchor, result.anchor, (argument 0).anchor, (argument 1).anchor]]

private def overlap : LiveRangeScan target :=
  { backedge with liveRanges := [range [param, input, recovery],
    range [result, argument 0, argument 1]] }
example : WellFormed machine overlap := by decide
#guard packedAnchors overlap (overlap.connections.map Connection.request) ==
    packedAnchors overlap []
example : PackingCorrect machine overlap (pack overlap (overlap.connections.map Connection.request)) :=
  pack_correct machine overlap (by decide) _

-- Different fixed registers may force a later split. They do not prevent packing.
private def fixedPair : LiveRangeScan target :=
  ⟨[range [{ param with requirement := .fixedLocation (.reg ⟨0⟩) }],
    range [{ lastDef with requirement := .fixedLocation (.reg ⟨1⟩) }]], []⟩
example : WellFormed machine fixedPair := by decide
#guard packedAnchors fixedPair [outer] == [[param.anchor, lastDef.anchor]]

-- The same register class does not suffice for different allocation widths.
private def widths : LiveRangeScan target :=
  ⟨[range [param], ⟨.gpr32, [⟨9, .defn, lastDef.anchor, .anyRegister, true⟩]⟩], []⟩
example : WellFormed machine widths := by decide
#guard packedAnchors widths [outer] == packedAnchors widths []
#guard packedAnchors gap [⟨.result ⟨99⟩, param.anchor⟩] == packedAnchors gap []
#guard packedAnchors ⟨[], []⟩ [outer] == []


-- The ranges are disjoint and have the same register class and width.
-- Only the difference in taggedness prevents this merge and edge binding.
private def mixedTags : LiveRangeScan target :=
  ⟨[range [param, argument 0],
    ⟨.taggedGpr64, [⟨9, .defn, lastDef.anchor, .anyLocation, false⟩]⟩], []⟩
example : WellFormed machine mixedTags := by decide
#guard packedAnchors mixedTags [outer] == packedAnchors mixedTags []
example : ¬ WellFormed machine { mixedTags with
    connections := [.blockEdge ⟨0⟩ (argument 0).anchor lastDef.anchor] } := by decide

end CloverJIT.Allocation.Examples
