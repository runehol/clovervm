import CloverJIT.Allocation.FrameLayout
import CloverJIT.MaterializerDifferential.Target

namespace CloverJIT.AllocationDifferential

open AArch64 Allocation MaterializerDifferential

structure ClassConfig where
  allocatable : List (Fin 64)
  saved : Fin 64
  temporary : Fin 64

abbrev ClassConfig.Valid (c : ClassConfig) : Prop :=
  c.saved ≠ c.temporary ∧ c.allocatable.Nodup ∧
    c.saved ∉ c.allocatable ∧ c.temporary ∉ c.allocatable

structure StackCell where
  byteOffset : Int
  size : Nat
  deriving DecidableEq

def StackCell.storage (cell : StackCell) : Storage := .stack cell.byteOffset cell.size

structure Config where
  registers : RegisterClass → ClassConfig
  fixedCells : List StackCell

/-- Check both pools and all fixed cells once, independently of a scan. -/
abbrev Config.Valid (cfg : Config) : Prop :=
  (cfg.registers .gpr).Valid ∧ (cfg.registers .simd).Valid ∧
    ∀ x ∈ cfg.fixedCells, ∀ y ∈ cfg.fixedCells, partialOverlap x.storage y.storage = false

theorem Config.Valid.pool {cfg : Config} (h : cfg.Valid) (c : RegisterClass) :
    (cfg.registers c).Valid := by
  cases c
  · exact h.1
  · exact h.2.1

def scratch (cfg : Config) : Scratch target where
  saved t := (t.registerClass, (cfg.registers t.registerClass).saved)
  temporary t := (t.registerClass, (cfg.registers t.registerClass).temporary)

/-- The two namespaces are logically disjoint. The physical register
    numbers of actual assignments are checked by validFixed below. -/
def interferes : Interference target
  | .program p, .program q => p = q ∨ partialOverlap p q
  | .scratch p, .scratch q => p = q
  | _, _ => False

def machine (cfg : Config) : AllocationTarget target where
  RegisterClass := RegisterClass
  classEq := inferInstance
  registerClass := AllocationType.registerClass
  Register := fun _ => Fin 64
  registers := fun c => (cfg.registers c).allocatable
  access := fun _ r => r
  stackOffset := fun s => s.byteOffset
  validFixed := fun {t} loc => match loc with
    | .reg r =>
      let pool := cfg.registers t.registerClass
      decide (r ≠ pool.saved ∧ r ≠ pool.temporary)
    | .stack s => cfg.fixedCells[s.index]? == some ⟨s.byteOffset, t.width⟩
  interferes := interferes
  interferenceDecidable := by
    intro x y
    cases x <;> cases y <;> simp only [interferes] <;> infer_instance

variable {cfg : Config}

private theorem registerStorage (cfg : Config) (t : AllocationType) :
    (machine cfg).registerStorage t =
      (cfg.registers t.registerClass).allocatable.map (Storage.reg t.registerClass) := by
  simp [AllocationTarget.registerStorage, AllocationTarget.candidates, machine,
    ProgramLocation.storage, target, Function.comp_def]

theorem targetLaws (h : cfg.Valid) : TargetLaws (machine cfg) (scratch cfg) where
  refl := by
    intro x
    cases x with
    | program => exact .inl rfl
    | scratch => rfl
  symm := by
    intro x y
    change interferes x y → interferes y x
    cases x <;> cases y <;> simp only [interferes]
    · rintro (rfl | overlap)
      · exact .inl rfl
      · right
        rename_i p q
        cases p <;> cases q <;> simp [partialOverlap] at * <;> grind
    · exact id
    · exact id
    · exact Eq.symm
  distinct := by
    intro t
    rw [registerStorage, List.Nodup, List.pairwise_map]
    exact (h.pool t.registerClass).2.1.imp (fun ne eq => ne (Storage.reg.inj eq).2)
  sameClass := by
    intro t u cls r
    change t.registerClass = u.registerClass at cls
    rw [registerStorage, registerStorage, cls]
  candidateValid := by
    intro t loc mem
    obtain ⟨r, hr, rfl⟩ := List.mem_map.mp mem
    obtain ⟨_, _, saved, temp⟩ := h.pool t.registerClass
    exact decide_eq_true ⟨fun eq => saved (eq ▸ hr), fun eq => temp (eq ▸ hr)⟩
  registerAlias := by
    intro t u r s _ _ hit
    obtain eq | overlap := hit
    · exact ⟨(Storage.reg.inj eq).1, eq⟩
    · contradiction
  fixedAlias := by
    intro t u x y hx hy hit
    obtain eq | overlap := hit
    · exact eq
    · have disjoint := h.2.2 _ (List.mem_of_getElem? (beq_iff_eq.mp hx))
        _ (List.mem_of_getElem? (beq_iff_eq.mp hy))
      exact False.elim (Bool.noConfusion (disjoint.symm.trans overlap))
  registerStack := by
    intro t u r s hit
    cases hit <;> contradiction
  widthPos := by intro t; cases t <;> decide
  stackStorage_eq := by
    intro t u x y width offset
    change x.byteOffset = y.byteOffset at offset
    change t.width = u.width at width
    change Storage.stack x.byteOffset t.width = .stack y.byteOffset u.width
    rw [offset, width]
  scratchSafe := by
    constructor
    · exact fun _ _ => id
    · exact fun _ _ => id
    · intro t u eq
      have cls : t.registerClass = u.registerClass := congrArg Prod.fst eq
      have same : (cfg.registers t.registerClass).saved =
          (cfg.registers u.registerClass).temporary := congrArg Prod.snd eq
      rw [cls] at same
      exact (h.pool u.registerClass).1 same
    · exact fun _ _ _ _ eq => congrArg AnyStorage.scratch eq
    · exact fun _ _ _ _ eq => congrArg AnyStorage.scratch eq

/-- Compare physical (class, number) pairs across namespaces, including
    assignments to slices without occurrences and scratch of any width. -/
theorem physicalScratchExcluded {bs : Array (Bundle target)} {s : Assignment bs}
    (legal : s.LocationsLegal (machine cfg)) {t : AllocationType} {r : Fin 64}
    (used : s.UsesLocation (t := t) (.physical (.reg r))) (u : AllocationType) :
    (t.registerClass, r) ≠ (scratch cfg).saved u ∧
    (t.registerClass, r) ≠ (scratch cfg).temporary u := by
  have ok := legal.used_valid used
  simp [machine] at ok
  simp [scratch]
  exact ⟨fun cls => cls ▸ ok.1, fun cls => cls ▸ ok.2⟩

end CloverJIT.AllocationDifferential
