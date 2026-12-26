import CloverJIT.Allocation.PublishedSequences
import CloverJIT.AllocationDifferential.Format
import CloverJIT.AllocationDifferential.FrameLayout
import CloverJIT.AllocationDifferential.Search
import CloverJIT.Resolver

namespace CloverJIT.AllocationDifferential

open Allocation MaterializerDifferential

structure CostWeights where
  move : Nat := 1
  load : Nat := 4
  store : Nat := 4
  fixup : Nat := 1
  stackOccurrence : Nat := 1

/-- Estimated dynamic counts, before applying the per-operation weights. -/
structure CostCounts where
  moves : Nat := 0
  loads : Nat := 0
  stores : Nat := 0
  fixups : Nat := 0
  stackOccurrences : Nat := 0
  deriving DecidableEq

def CostCounts.cost (c : CostCounts) (weights : CostWeights := {}) : Nat :=
  c.moves * weights.move + c.loads * weights.load + c.stores * weights.store +
    c.fixups * weights.fixup + c.stackOccurrences * weights.stackOccurrence

def CostCounts.addSequence (counts : CostCounts) (frequency : Nat) (seq : Sequence target) :
    CostCounts :=
  (lowerSequence seq).foldl (fun c copy => match copy with
    | .mov .. => { c with moves := c.moves + frequency }
    | .loadStack .. => { c with loads := c.loads + frequency }
    | .storeStack .. => { c with stores := c.stores + frequency }) counts

/-- WellFormed gives every binding on an arm the same pair of positions.
    Charge the parallel copy once, even if it serves multiple parameters. -/
private def edgeFrequencies (p : Problem) : List (BlockEdgeId × Nat) :=
  (p.scan.edgeBindings.map fun b =>
    (b.edge, min (p.frequencies.lookup b.exitPosition)
      (p.frequencies.lookup b.entryPosition))).eraseDups

/-- Precompute the scan-dependent part once. The emitter compares locations
    after the incoming transfers, even if packing originally merged the pair. -/
private def reusedInputs (p : Problem) : List (OccurrenceAnchor × OccurrenceAnchor × Nat) :=
  p.scan.connections.filterMap fun
    | .blockEdge .. => none
    | c@(.sameAsInput ..) => do
      let input := c.source
      let result := c.destination
      let (pos, _) ← p.scan.endpoint input
      return (input, result, p.frequencies.lookup pos)

/-- Count each marked occurrence at its own frequency. Coverage length
    matters to eviction priority only. -/
private def markedOccurrences (p : Problem) : List (OccurrenceAnchor × Nat) :=
  p.scan.liveRanges.flatMap fun r =>
    r.occurrences.filterMap fun o =>
      if o.benefitsFromRegister then some (o.anchor, p.frequencies.lookup o.position) else none

variable {bs : Array (Bundle target)}

/-- Score split and edge phases independently. The scan lacks the graph
    attachment information for composing a block exit with each arm. -/
def publicationCounts (p : Problem) :=
  let edges := edgeFrequencies p
  let reused := reusedInputs p
  let marked := markedOccurrences p
  fun (pub : Publication target) (unique : pub.UniqueDestinations) =>
    let splits := pub.splits.foldl (fun (counts : CostCounts) row =>
      counts.addSequence (p.frequencies.lookup row.1) (pub.splitSequence unique row.1)) {}
    let copies := edges.foldl (fun counts row =>
      counts.addSequence row.2 (pub.edgeSequence unique row.1)) splits
    let storage := fun anchor => (pub.occurrences.lookup anchor).map (·.snd.storage)
    let fixups := reused.foldl (fun n (input, result, freq) =>
      if storage input == storage result then n else n + freq) 0
    let stackOccurrences := marked.foldl (fun n (anchor, freq) =>
      match storage anchor with
      | some (.stack ..) => n + freq
      | _ => n) 0
    { copies with fixups, stackOccurrences }

def costCounts (p : Problem) (packed : PackingCorrect (machine p.config) p.scan bs) :=
  let count := publicationCounts p
  fun (s : Assignment bs) (valid : s.Valid (machine p.config)) (done : s.Complete)
      (supported : EightByteSpills s) =>
    let pub := s.publish (frameLayout p.config) p.wellFormed packed valid.1 done
    let unique := Assignment.publish_unique (targetLaws p.valid)
      (frameLayoutLaws valid.2.1 supported) p.wellFormed packed valid.1 valid.2.2 done
    count pub unique

/-- The eight-byte fixture layout must support every completion considered
    by the search, including spill-only bridges. -/
theorem eightByteSpills_of_width (width : ∀ b ∈ bs, target.width b.allocationType = 8)
    {s : Assignment bs} {cfg : Config} (legal : s.LocationsLegal (machine cfg)) :
    EightByteSpills s := by
  intro id mem
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp mem
  obtain ⟨x, hx, loc⟩ := List.mem_filterMap.mp row
  cases eq : x.location with
  | none => simp [eq] at loc
  | some l =>
    cases l with
    | physical => simp [eq] at loc
    | spill slot =>
      simp [eq] at loc
      subst slot
      exact (legal.used_valid (s.usesLocation hx eq)).trans (width _ (Array.getElem_mem i.isLt))

def allocationScore (p : Problem) (packed : PackingCorrect (machine p.config) p.scan bs)
    (width : ∀ b ∈ bs, target.width b.allocationType = 8)
    (weights : CostWeights := {}) : Score (machine p.config) bs :=
  let count := costCounts p packed
  fun s valid done =>
    (count s valid done (eightByteSpills_of_width width valid.2.1)).cost weights

end CloverJIT.AllocationDifferential
