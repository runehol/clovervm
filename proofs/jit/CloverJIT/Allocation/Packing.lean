import CloverJIT.Allocation.Problem

namespace CloverJIT.Allocation

/-- Temporary packing state. The type agreement proof is erased at runtime. -/
structure PackingBundle (T : Target) where
  allocationType : T.AllocationType
  ranges : List (LiveRange T)
  uniform : ∀ r ∈ ranges, r.allocationType = allocationType

/-- Immutable input to assignment. Slice indices refer to this list. -/
structure Bundle (T : Target) where
  allocationType : T.AllocationType
  occurrences : List (Occurrence T allocationType)

variable {T : Target}

namespace PackingBundle

def promote (r : LiveRange T) : PackingBundle T :=
  ⟨r.allocationType, [r], by simp⟩

/-- The empty default is unreachable for well-formed ranges. -/
def interval (r : LiveRange T) : Interval := r.coverage.getD ⟨0, 0⟩

abbrev before (x y : LiveRange T) := (interval x).stop ≤ (interval y).start

/-- A range may stay at the merge head across many comparisons. Read
    only its definition so we never walk its uses to compare starts. -/
def start (r : LiveRange T) : Position :=
  match r.occurrences with
  | [] => 0
  | d :: _ => d.minimumCoverage.start

def byStart (x y : LiveRange T) : Bool :=
  decide (start x ≤ start y)

/-- Only consecutive ranges need comparison after the sorted merge. -/
def ordered : List (LiveRange T) → Bool
  | x :: y :: rest => decide (before x y) && ordered (y :: rest)
  | _ => true

def mergedRanges (x y : PackingBundle T) := x.ranges.merge y.ranges byStart

theorem mergedRanges_perm (x y : PackingBundle T) :
    (mergedRanges x y).Perm (x.ranges ++ y.ranges) :=
  List.merge_perm_append _

def merge (x y : PackingBundle T) : Option (PackingBundle T) :=
  if eq : x.allocationType = y.allocationType then
    let rs := mergedRanges x y
    if ordered rs then
      some ⟨x.allocationType, rs, by
        intro r hr
        rcases List.mem_append.mp ((mergedRanges_perm x y).mem_iff.mp hr) with h | h
        · exact x.uniform r h
        · exact (y.uniform r h).trans eq.symm⟩
    else none
  else none

/-- Perform the only conversion between the range and bundle type indices
    when concatenating the final definition-use groups. -/
def finalize (b : PackingBundle T) : Bundle T :=
  ⟨b.allocationType, b.ranges.attach.flatMap fun (r : {r // r ∈ b.ranges}) =>
    (b.uniform r.val r.property) ▸ r.val.occurrences⟩

def owns (b : PackingBundle T) (anchor : OccurrenceAnchor) : Bool :=
  b.ranges.any fun r => r.occurrences.any (·.anchor == anchor)

/-- Look up a current owner by stable anchor and remove it from the search. -/
def extract (anchor : OccurrenceAnchor) :
    List (PackingBundle T) → Option (PackingBundle T × List (PackingBundle T))
  | [] => none
  | b :: bs =>
    if b.owns anchor then some (b, bs)
    else (extract anchor bs).map fun (owner, rest) => (owner, b :: rest)

end PackingBundle

structure MergeRequest where
  left : OccurrenceAnchor
  right : OccurrenceAnchor

def Connection.request : Connection → MergeRequest
  | .blockEdge _ x y | .sameAsInput x y => ⟨x, y⟩

/-- Removing the first owner makes a repeated or same-bundle request a no-op.
    A failed lookup or merge leaves the entire original partition intact. -/
def tryMerge (bs : List (PackingBundle T)) (req : MergeRequest) : List (PackingBundle T) :=
  match PackingBundle.extract req.left bs with
  | some (x, rest) =>
    match PackingBundle.extract req.right rest with
    | some (y, others) =>
      match x.merge y with
      | some z => z :: others
      | none => bs
    | none => bs
  | none => bs

def pack (s : LiveRangeScan T) (requests : List MergeRequest) : Array (Bundle T) :=
  let initial := s.liveRanges.map PackingBundle.promote
  let packed := requests.foldl tryMerge initial
  (packed.map PackingBundle.finalize).toArray

end CloverJIT.Allocation
