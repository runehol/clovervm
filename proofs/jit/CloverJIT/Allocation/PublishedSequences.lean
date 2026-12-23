import CloverJIT.Allocation.EdgeDestinations
import CloverJIT.Allocation.StorageCompatibility

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {a : AllocationTarget T}
  {scan : LiveRangeScan T} {s : Assignment bs} {frame : FrameLayout T} {scratch : Scratch T}

namespace Publication

/-- Proof only. Once supplied, neither lookup needs the allocation or the graph. -/
structure UniqueDestinations (pub : Publication T) : Prop where
  splits : ∀ row ∈ pub.splits, (row.2.map (·.dst.storage)).Nodup
  edges : ∀ row ∈ pub.edges, (row.2.map (·.dst.storage)).Nodup

variable {K : Type} [DecidableEq K]

private theorem lookup_mem {rows : List (K × List (Transfer T))} {key : K}
    {moves : List (Transfer T)} (hit : rows.lookup key = some moves) :
    (key, moves) ∈ rows := by
  obtain ⟨pre, post, eq, _⟩ := List.lookup_eq_some_iff.mp hit
  exact eq ▸ List.mem_append_right _ List.mem_cons_self

/-- One table lookup, with no destination check or copy of the transfer list. -/
private def sequenceAt (rows : List (K × List (Transfer T)))
    (unique : ∀ row ∈ rows, (row.2.map (·.dst.storage)).Nodup) (key : K) : Sequence T :=
  match hit : rows.lookup key with
  | none => []
  | some moves => [⟨moves, unique (key, moves) (lookup_mem hit)⟩]

def splitSequence (pub : Publication T) (h : pub.UniqueDestinations) (p : Position) : Sequence T :=
  sequenceAt pub.splits h.splits p

def edgeSequence (pub : Publication T) (h : pub.UniqueDestinations) (e : BlockEdgeId) : Sequence T :=
  sequenceAt pub.edges h.edges e

private theorem sequenceAt_exact (rows : List (K × List (Transfer T)))
    (unique : ∀ row ∈ rows, (row.2.map (·.dst.storage)).Nodup) (key : K) :
    (sequenceAt rows unique key).map ParallelTransfer.assignments = (rows.lookup key).toList := by
  unfold sequenceAt
  split <;> rename_i hit <;> exact (congrArg Option.toList hit).symm

variable {pub : Publication T}

theorem splitSequence_exact (h : pub.UniqueDestinations) (p : Position) :
    (pub.splitSequence h p).map ParallelTransfer.assignments = (pub.splits.lookup p).toList :=
  sequenceAt_exact _ _ _

theorem edgeSequence_exact (h : pub.UniqueDestinations) (e : BlockEdgeId) :
    (pub.edgeSequence h e).map ParallelTransfer.assignments = (pub.edges.lookup e).toList :=
  sequenceAt_exact _ _ _

private theorem sequenceAt_mem (rows : List (K × List (Transfer T)))
    (unique : ∀ row ∈ rows, (row.2.map (·.dst.storage)).Nodup) (key : K)
    {phase : ParallelTransfer T} (mem : phase ∈ sequenceAt rows unique key) :
    (key, phase.assignments) ∈ rows := by
  have hit := List.mem_map_of_mem (f := ParallelTransfer.assignments) mem
  rw [sequenceAt_exact] at hit
  exact lookup_mem (by simpa using hit)

/-- Every move in every phase was published. This property composes across
    boundaries even when a later phase writes the same storage again. -/
abbrev ContainsSequence (pub : Publication T) (seq : Sequence T) : Prop :=
  ∀ phase ∈ seq, ∀ m ∈ phase.assignments, pub.Contains m

theorem contains_splitSequence (h : pub.UniqueDestinations) (p : Position) :
    pub.ContainsSequence (pub.splitSequence h p) := by
  intro phase mem m hm
  exact Or.inl ⟨_, sequenceAt_mem pub.splits h.splits p mem, hm⟩

theorem contains_edgeSequence (h : pub.UniqueDestinations) (e : BlockEdgeId) :
    pub.ContainsSequence (pub.edgeSequence h e) := by
  intro phase mem m hm
  exact Or.inr ⟨_, sequenceAt_mem pub.edges h.edges e mem, hm⟩

theorem ContainsSequence.append {xs ys : Sequence T}
    (left : pub.ContainsSequence xs) (right : pub.ContainsSequence ys) :
    pub.ContainsSequence (xs ++ ys) := by
  intro phase mem
  exact (List.mem_append.mp mem).elim (left phase) (right phase)

end Publication

theorem Assignment.publish_unique (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (part : s.Partitioned)
    (free : s.ConflictFree a) (done : s.Complete) :
    (s.publish frame wf packed part done).UniqueDestinations :=
  ⟨split_destinations target laws wf packed part free done,
   edge_destinations target laws wf packed part free done⟩

/-- A common exit and a selected edge remain separate parallel phases. -/
theorem Assignment.compatibleExitEdge (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (wf : WellFormed a scan)
    (packed : PackingCorrect a scan bs) (valid : s.Valid a) (done : s.Complete)
    (p : Position) (e : BlockEdgeId) :
    let pub := s.publish frame wf packed valid.1 done
    let h := publish_unique target laws wf packed valid.1 valid.2.2 done
    CompatibleStorage a.interferes (Mentions (ofSchedule
      (pub.splitSequence h p ++ pub.edgeSequence h e))) := by
  intro pub h
  exact compatibleSequence target laws valid.2.1 wf packed valid.1 done
    (Publication.ContainsSequence.append (Publication.contains_splitSequence h p)
      (Publication.contains_edgeSequence h e))

end CloverJIT.Allocation
