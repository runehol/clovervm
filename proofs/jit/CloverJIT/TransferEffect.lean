import CloverJIT.Transfer

namespace CloverJIT

/-- Follow at most one assignment. All sources in a phase are read simultaneously. -/
def lookup {L : Type} [DecidableEq L] (phase : Provenance L) (loc : L) : L :=
  match phase.find? (fun t => decide (t.dst = loc)) with
  | some t => t.src
  | none   => loc

/-- Phases are in execution order. Trace the final destination backwards to its input. -/
def origin {L : Type} [DecidableEq L] (phases : List (Provenance L)) (dst : L) : L :=
  phases.foldr lookup dst

/-- Each sequential copy forms its own phase, including writes to scratch. -/
def copyPhase {cls : RegisterClass} : InsertedCopy cls → CopyProvenance cls
  | .mov dst src        => [⟨.reg dst, .reg src⟩]
  | .loadStack dst src  => [⟨.reg dst, .stack src⟩]
  | .storeStack dst src => [⟨.stack dst, .reg src⟩]

/-- Only program destinations are observable. A scratch origin exposes a
    surviving dependence on the initial contents of a scratch register. -/
abbrev ClassEffect (cls : RegisterClass) :=
  ProgramLocation cls → AnyLocation cls

def scheduledOrigin {cls : RegisterClass}
    (phases : TransferSequence cls) (dst : ProgramLocation cls) : ProgramLocation cls :=
  origin (phases.map ParallelTransfer.assignments) dst

def scheduledEffect {cls : RegisterClass} (phases : TransferSequence cls) : ClassEffect cls :=
  fun dst => (scheduledOrigin phases dst).embed

def copyEffect {cls : RegisterClass} (copies : List (InsertedCopy cls)) : ClassEffect cls :=
  fun dst => origin (copies.map copyPhase) dst.embed

abbrev TransferEffect := (cls : RegisterClass) → ClassEffect cls

end CloverJIT
