import CloverJIT.Allocation.FrameLayout
import CloverJIT.Allocation.PublicationProofs
import CloverJIT.InferenceProofs

namespace CloverJIT.Allocation

variable {T : Target} {bs : Array (Bundle T)} {t u : T.AllocationType}
  {s : Assignment bs} {a : AllocationTarget T} {frame : FrameLayout T}
  {scratch : Scratch T} {scan : LiveRangeScan T}

/-- All assigned storage, including empty bridges and values absent from
    every transfer. No liveness restriction applies to this set. -/
def Assignment.ProjectedStorage (s : Assignment bs) (frame : FrameLayout T)
    (p : T.ProgramStorage) : Prop :=
  ∃ t, ∃ loc : Location T t, s.UsesLocation loc ∧ (loc.project frame).storage = p

theorem WellFormed.fixedAlias (wf : WellFormed a scan) : scan.FixedAlias a :=
  wf.2.2.2.2.2

/-- A physical stack placement needs a fixed occurrence in the slice.
    Packing preserves that occurrence and its allocation type. -/
theorem Assignment.LocationsLegal.used_fixedCell (legal : s.LocationsLegal a)
    (target : TargetLaws a scratch) (packed : PackingCorrect a scan bs)
    {cell : T.StackAccess t} (used : s.UsesLocation (.physical (.stack cell))) :
    T.stackStorage cell ∈ scan.fixedCells := by
  obtain ⟨x, os, accepts, entries⟩ := legal.used_accepts used
  simp only [Slice.accepts, Bool.and_eq_true, Bool.false_or, List.any_eq_true,
    List.all_eq_true] at accepts
  obtain ⟨⟨_, o, mem, fixed⟩, all⟩ := accepts
  have same := all o mem
  have scanned := packed.conserved.mem_iff.mp (entries o
    (List.mem_of_mem_drop (List.mem_of_mem_take mem)))
  cases req : o.requirement with
  | anyLocation | anyRegister => simp [req] at fixed
  | fixedLocation p =>
    simp only [req, LocationRequirement.accepts, decide_eq_true_eq] at same
    cases p with
    | reg r =>
      apply False.elim
      apply target.registerStack r cell
      change T.registerStorage r = T.stackStorage cell at same
      rw [same]
      exact target.refl _
    | stack c =>
      change T.stackStorage c = T.stackStorage cell at same
      exact List.mem_filterMap.mpr ⟨_, scanned, by simp [req, same]⟩

/-- Equal storage is required even when the accesses occur in different
    phases, possibly at different allocation types. -/
theorem FrameLayoutLaws.storage_eq (laws : FrameLayoutLaws a s frame)
    (target : TargetLaws a scratch) (legal : s.LocationsLegal a)
    (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    {x : Location T t} {y : Location T u} (hx : s.UsesLocation x) (hy : s.UsesLocation y)
    (alias : a.interferes (.program (x.project frame).storage)
      (.program (y.project frame).storage)) :
    (x.project frame).storage = (y.project frame).storage := by
  have before := laws.reflects target hx hy alias
  cases x with
  | spill i =>
    cases y with
    | physical => contradiction
    | spill j =>
      have eq : i = j := eq_of_beq before
      subst j
      exact laws.sameSlot target legal i hx hy
  | physical x =>
    cases y with
    | spill => contradiction
    | physical y =>
      cases x with
      | reg r =>
        cases y with
        | reg q =>
          exact (target.registerAlias r q (legal.used_valid hx) (legal.used_valid hy)
            alias).2
        | stack c => exact (target.registerStack r c alias).elim
      | stack c =>
        cases y with
        | reg r => exact (target.registerStack r c (target.symm _ _ alias)).elim
        | stack =>
          exact wf.fixedAlias _ (legal.used_fixedCell target packed hx)
            _ (legal.used_fixedCell target packed hy) alias

theorem Assignment.compatibleStorage (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (legal : s.LocationsLegal a)
    (wf : WellFormed a scan) (packed : PackingCorrect a scan bs) :
    CompatibleStorage a.interferes (s.ProjectedStorage frame) := by
  rintro _ _ ⟨_, x, hx, rfl⟩ ⟨_, y, hy, rfl⟩ alias
  exact congrArg AnyStorage.program (laws.storage_eq target legal wf packed hx hy alias)

/-- A successful occurrence lookup names storage from an assigned slice. -/
theorem Assignment.lookup_storage {anchor : OccurrenceAnchor} {loc : ProgramLocation T t}
    (hit : (s.occurrenceAssignments frame).lookup anchor = some ⟨t, loc⟩) :
    s.ProjectedStorage frame loc.storage := by
  obtain ⟨pre, post, eq, _⟩ := List.lookup_eq_some_iff.mp hit
  have mem : (anchor, (⟨t, loc⟩ : PhysicalLocation T)) ∈ s.occurrenceAssignments frame :=
    eq ▸ List.mem_append_right _ List.mem_cons_self
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp mem
  obtain ⟨x, hx, entry⟩ := List.mem_flatMap.mp row
  cases assigned : x.location with
  | none => simp [assigned] at entry
  | some l =>
    simp only [assigned] at entry
    obtain ⟨o, _, eq⟩ := List.mem_map.mp entry
    cases eq
    exact ⟨_, l, usesLocation hx assigned, rfl⟩

namespace Publication

/-- Membership in either table suffices, regardless of phase or arm. -/
def Contains (pub : Publication T) (m : Transfer T) : Prop :=
  (∃ row ∈ pub.splits, m ∈ row.2) ∨ (∃ row ∈ pub.edges, m ∈ row.2)

variable {K : Type} {m : Transfer T}

private theorem group_member [DecidableEq K] {moves : List (K × Transfer T)}
    (mem : ∃ row ∈ group moves, m ∈ row.2) : ∃ k, (k, m) ∈ moves := by
  obtain ⟨row, hr, hm⟩ := mem
  obtain ⟨key, _, rfl⟩ := List.mem_map.mp hr
  obtain ⟨⟨k, x⟩, hx, eq⟩ := List.mem_filterMap.mp hm
  by_cases same : key = k
  · simp [same] at eq
    subst x
    exact ⟨k, hx⟩
  · simp [same] at eq

private theorem move_storage {key k : K} {src dst : ProgramLocation T t}
    (source : s.ProjectedStorage frame src.storage)
    (dest : s.ProjectedStorage frame dst.storage)
    (eq : move key src dst = some (k, m)) :
    s.ProjectedStorage frame m.src.storage ∧ s.ProjectedStorage frame m.dst.storage := by
  unfold move at eq
  split at eq
  · contradiction
  · cases eq
    exact ⟨source, dest⟩

private theorem edge_storage (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete)
    (mem : ∃ row ∈ (s.publish frame wf packed part done).edges, m ∈ row.2) :
    s.ProjectedStorage frame m.src.storage ∧ s.ProjectedStorage frame m.dst.storage := by
  obtain ⟨e, hm⟩ := group_member mem
  obtain ⟨c, hc, eq⟩ := List.mem_filterMap.mp hm
  cases c with
  | sameAsInput => contradiction
  | blockEdge edge arg param =>
    obtain ⟨_, _, _, left, right, copy⟩ :=
      edgeMove_binding done part packed (wf.2.2.1 _ hc) frame
    rw [copy] at eq
    exact move_storage (Assignment.lookup_storage left) (Assignment.lookup_storage right) eq

private theorem split_storage (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete)
    (mem : ∃ row ∈ (s.publish frame wf packed part done).splits, m ∈ row.2) :
    s.ProjectedStorage frame m.src.storage ∧ s.ProjectedStorage frame m.dst.storage := by
  rw [Assignment.publish_splits] at mem
  obtain ⟨p, hm⟩ := group_member mem
  obtain ⟨i, _, row⟩ := List.mem_flatMap.mp hm
  obtain ⟨x, hx, eq⟩ := List.mem_filterMap.mp row
  cases inc : x.incoming with
  | none => simp [receive, inc] at eq
  | some q =>
    obtain ⟨src, l, r, _, hs, left, right, copy⟩ :=
      split_binding (part i) (packed.valid _ (Array.getElem_mem i.isLt))
        (Assignment.complete_iff.mp done i) hx inc frame
    rw [copy] at eq
    exact move_storage ⟨_, l, Assignment.usesLocation hs left, rfl⟩
      ⟨_, r, Assignment.usesLocation hx right, rfl⟩ eq

/-- Both ends of every published transfer belong to the allocation. -/
theorem transfer_storage (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete)
    (mem : (s.publish frame wf packed part done).Contains m) :
    s.ProjectedStorage frame m.src.storage ∧ s.ProjectedStorage frame m.dst.storage :=
  mem.elim (split_storage wf packed part done) (edge_storage wf packed part done)

end Publication

/-- Compatibility survives any grouping of published moves into phases,
    including a block exit followed by either edge. Type consistency is a
    separate condition on the actual execution order. -/
theorem Assignment.compatibleSequence (target : TargetLaws a scratch)
    (laws : FrameLayoutLaws a s frame) (legal : s.LocationsLegal a)
    (wf : WellFormed a scan) (packed : PackingCorrect a scan bs)
    (part : s.Partitioned) (done : s.Complete) {seq : Sequence T}
    (published : ∀ phase ∈ seq, ∀ m ∈ phase.assignments,
      (s.publish frame wf packed part done).Contains m) :
    CompatibleStorage a.interferes (Mentions (ofSchedule seq)) := by
  apply compatible_of_subset (compatibleStorage target laws legal wf packed)
  rintro loc ⟨phase, hp, x, hx, side⟩
  obtain ⟨p, inSeq, rfl⟩ := List.mem_map.mp hp
  obtain ⟨m, hm, rfl⟩ := List.mem_map.mp hx
  have ends := Publication.transfer_storage wf packed part done (published p inSeq m hm)
  rcases side with src | dst
  · exact AnyStorage.program.inj src ▸ ends.1
  · exact AnyStorage.program.inj dst ▸ ends.2

end CloverJIT.Allocation
