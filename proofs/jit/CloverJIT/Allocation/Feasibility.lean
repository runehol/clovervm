import CloverJIT.Allocation.Problem

namespace CloverJIT.Allocation

variable {T : Target}

/-- Forget access width when counting distinct physical candidates. -/
def AllocationTarget.registerStorage (a : AllocationTarget T) (t : T.AllocationType) :
    List T.ProgramStorage :=
  (a.candidates t).map ProgramLocation.storage

/-- Backend obligations shared by all scans. Scratch safety covers all program
    storage, including registers absent from the allocatable set. -/
structure TargetLaws (a : AllocationTarget T) (scratch : Scratch T) : Prop where
  refl : ∀ x, a.interferes x x
  symm : ∀ x y, a.interferes x y → a.interferes y x
  distinct : ∀ t, (a.registerStorage t).Nodup
  sameClass : ∀ t u, a.registerClass t = a.registerClass u →
    a.registerStorage t = a.registerStorage u
  candidateValid : ∀ t, ∀ loc ∈ a.candidates t, a.validFixed loc
  registerAlias : ∀ {t u} (r : T.ProgramRegisterAccess t) (s : T.ProgramRegisterAccess u),
    a.validFixed (.reg r) → a.validFixed (.reg s) →
    a.interferes (.program (T.registerStorage r)) (.program (T.registerStorage s)) →
    a.registerClass t = a.registerClass u ∧ T.registerStorage r = T.registerStorage s
  /-- Fixed stack accesses name whole cells, even across disjoint lifetimes. -/
  fixedAlias : ∀ {t u} {x : T.StackAccess t} {y : T.StackAccess u},
    a.validFixed (.stack x) → a.validFixed (.stack y) →
    a.interferes (.program (T.stackStorage x)) (.program (T.stackStorage y)) →
    T.stackStorage x = T.stackStorage y
  registerStack : ∀ {t u} (r : T.ProgramRegisterAccess t) (s : T.StackAccess u),
    ¬ a.interferes (.program (T.registerStorage r)) (.program (T.stackStorage s))
  widthPos : ∀ t, 0 < T.width t
  /-- Equal byte extents identify the same cell regardless of access type. -/
  stackStorage_eq : ∀ {t u} (x : T.StackAccess t) (y : T.StackAccess u),
    T.width t = T.width u → a.stackOffset x = a.stackOffset y →
    T.stackStorage x = T.stackStorage y
  scratchSafe : ScratchSafe a.interferes scratch

/-- A fixed access reserves its storage over the entire minimum interval. -/
structure FixedDemand (T : Target) where
  interval : Interval
  storage : T.ProgramStorage

/-- Keep the anchor even for repeated operands of the same value. -/
structure RegisterDemand (T : Target) where
  interval : Interval
  ty : T.AllocationType
  anchor : OccurrenceAnchor

def LiveRangeScan.fixedDemands (s : LiveRangeScan T) : List (FixedDemand T) :=
  s.liveRanges.flatMap fun r => r.occurrences.filterMap fun o =>
    match o.requirement with
    | .fixedLocation loc => some ⟨o.minimumCoverage, loc.storage⟩
    | _ => none

def LiveRangeScan.registerDemands (s : LiveRangeScan T) : List (RegisterDemand T) :=
  s.liveRanges.flatMap fun r => r.occurrences.filterMap fun o =>
    match o.requirement with
    | .anyRegister => some ⟨o.minimumCoverage, r.allocationType, o.anchor⟩
    | _ => none

abbrev FixedDemand.compatible (a : AllocationTarget T) (x y : FixedDemand T) : Prop :=
  x.interval.overlaps y.interval → ¬ a.interferes (.program x.storage) (.program y.storage)

/-- An Early or Late half counts full demands too. A full interval
    counts only demands that require the same register throughout. -/
def demand (a : AllocationTarget T) (flex : List (RegisterDemand T))
    (t : T.AllocationType) (m : Interval) : List OccurrenceAnchor :=
  (flex.filter fun d => decide (a.registerClass d.ty = a.registerClass t ∧
    d.interval.covers m)).map (·.anchor)

/-- Reserve fixed storage even when the allocator has yet to place it.
    A full interval needs a register free in both halves. -/
def available (a : AllocationTarget T) (fixed : List (FixedDemand T))
    (t : T.AllocationType) (m : Interval) : List T.ProgramStorage :=
  (a.registerStorage t).filter fun r =>
    fixed.all fun f => decide (m.overlaps f.interval →
      ¬ a.interferes (.program r) (.program f.storage))

def phases (p : Position) : List Interval :=
  [⟨early p, late p⟩, ⟨late p, next p⟩, ⟨early p, next p⟩]

abbrev CapacityAt (a : AllocationTarget T) (fixed : List (FixedDemand T))
    (flex : List (RegisterDemand T)) (t : T.AllocationType) (m : Interval) : Prop :=
  (demand a flex t m).length ≤ (available a fixed t m).length

/-- Enumerate only occupied instruction/type pairs. Empty demand satisfies
    every bound. Entry and exit use the same positions as ordinary instructions. -/
def sites (flex : List (RegisterDemand T)) : List (T.AllocationType × Position) :=
  (flex.map fun d => (d.ty, early d.interval.start)).eraseDups

abbrev Feasible (a : AllocationTarget T) (s : LiveRangeScan T) : Prop :=
  let fixed := s.fixedDemands
  let flex := s.registerDemands
  fixed.Pairwise (FixedDemand.compatible a) ∧
    ∀ site ∈ sites flex, ∀ m ∈ phases site.2, CapacityAt a fixed flex site.1 m

end CloverJIT.Allocation
