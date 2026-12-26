import CloverJIT.AllocationDifferential.Target

namespace CloverJIT.AllocationDifferential

open Allocation MaterializerDifferential

variable {t : target.AllocationType}

/-- Intersect requirements directly, using the same storage identity and
    register pool as placement. Keep the first spelling of a fixed cell. -/
private def intersect (a : AllocationTarget target) :
    LocationRequirement target t → LocationRequirement target t →
    Option (LocationRequirement target t)
  | .fixedLocation x, r => if r.accepts a (.physical x) then some (.fixedLocation x) else none
  | r, .fixedLocation x => if r.accepts a (.physical x) then some (.fixedLocation x) else none
  | .anyRegister, _ | _, .anyRegister => some .anyRegister
  | .anyLocation _, .anyLocation _ => some (.anyLocation .none)

/-- An error carries the first incompatible index in the immutable bundle. -/
def summarize (a : AllocationTarget target) (index : Nat)
    (os : List (Occurrence target t)) (r : LocationRequirement target t := .anyLocation .none) :
    Except Nat (LocationRequirement target t) :=
  match os with
  | [] => .ok r
  | o :: rest =>
    match intersect a r o.requirement with
    | none => .error index
    | some next => summarize a (index + 1) rest next

private theorem intersect_accepts (a : AllocationTarget target)
    (x y : LocationRequirement target t) (loc : Location target t) :
    ((intersect a x y).any fun r => r.accepts a loc) =
      (x.accepts a loc && y.accepts a loc) := by
  cases x <;> cases y <;> cases loc <;>
    simp [intersect, apply_ite (Option.any _), LocationRequirement.accepts]
    <;> grind [ProgramLocation.storage, cases ProgramLocation]

/-- The direct scan accepts exactly the locations allowed by all selected
    occurrences. Suitability and interference are separate placement checks. -/
theorem summarize_accepts (a : AllocationTarget target) (index : Nat)
    (os : List (Occurrence target t)) (loc : Location target t) :
    ((summarize a index os).toOption.any fun r => r.accepts a loc) =
      os.all (fun o => o.requirement.accepts a loc) := by
  suffices ∀ r : LocationRequirement target t,
      ((summarize a index os r).toOption.any fun q => q.accepts a loc) =
        (r.accepts a loc && os.all fun o => o.requirement.accepts a loc) by
    simpa [LocationRequirement.accepts] using this (.anyLocation .none)
  induction os generalizing index with
  | nil => simp [summarize, Except.toOption]
  | cons o rest ih =>
    intro r
    have h := intersect_accepts a r o.requirement loc
    cases eq : intersect a r o.requirement with
    | none =>
      simp only [eq, Option.any] at h
      simp [summarize, eq, Except.toOption, ← Bool.and_assoc, ← h]
    | some =>
      simp only [eq, Option.any] at h
      simp [summarize, eq, ih, h, ← Bool.and_assoc]

end CloverJIT.AllocationDifferential
