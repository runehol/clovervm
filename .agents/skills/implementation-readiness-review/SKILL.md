---
name: implementation-readiness-review
description: Agree on a concrete sketch before a nontrivial clovervm design is implemented, or when explicitly asked for a readiness review. Reuse an agreed sketch.
---

# Implementation Readiness Review

Establish that the user and Codex mean the same concrete design before editing
code. Treat the code sketch as the shared destination, not as a comprehensive
design report.

## Workflow

1. Read the current conversation, accepted design authority, and nearby source
   patterns. Use prior decisions as inputs, but make every decision that
   materially shapes the implementation visible in the sketch.
2. Identify only material points that remain too vague or contradictory to
   implement safely.
3. Present the smallest code sketch that makes the intended types,
   responsibilities, ownership relationships, phase boundaries, and main call
   path concrete.
4. Use a representative awkward case only when it exposes whether the sketch
   actually supports the accepted design.
5. If questions remain, ask only those that block implementation. State what
   approval would cover, how to verify it, and where work will stop. Distinguish
   permission to implement from permission to commit. A plan may describe
   several steps beyond the proposed stopping point.

## Investigate the existing design

Before proposing a change, trace the relevant data through its producers,
transformations and consumers. Identify existing representations,
responsibilities and invariants that the change affects.

Consider whether the proposed change exposes redundant abstractions,
incomplete implementations or inconsistencies in the existing design.
Surface consequential findings even when they fall outside the immediate
implementation boundary.

Keep the investigation proportional to the change. The readiness sketch
should remain compact.

## Prefer architectural simplicity

Prefer the smallest design that satisfies the agreed requirements. Consider
extending or eliminating existing abstractions before introducing new ones.

Establish which layer owns each invariant. Avoid repeating validation,
policy or representation across layers without a concrete reason.

Distinguish realistic recoverable failures from broken compiler invariants
and accepted limitations. Do not introduce machinery solely to accommodate
hypothetical failure modes or future requirements.

Test observable behavior and meaningful contracts. Avoid tests that
constrain incidental implementation details.

## Preserve settled decisions

Treat accepted and explicitly rejected design choices as constraints on
subsequent implementation slices. Do not reintroduce rejected mechanisms
indirectly through validation, error handling, tests or supporting
abstractions.

Reopen a settled decision only when new evidence materially changes its
premises. Explain that evidence before proposing a change.

## Code Sketch

Include only what is needed to confirm direction:

- intended type and method names;
- fields that express important identity, ownership, or lifetime relationships;
- the main construction or call path;
- what the proposed slice implements and what it only prepares for later.

When a choice changes how a consumer must use the result, show one concrete
use in the sketch. Say what state the operation reads or changes and whether
correctness depends on call order, lifetime or a particular phase.

Call out new state, special cases or execution paths that materially shape
the design. Show the simplest alternative using existing machinery and why
it falls short. If the choice is still open, make a recommendation before
editing.

Omit ordinary method bodies, boilerplate, exhaustive accessors, and speculative
future APIs.

## Combine review with the next sketch

When a slice is ready for review and the next step is known, report the
result, verification and any deviations alongside a compact sketch of the
next step. Prepare it read-only against the current diff. Keep the diff
uncommitted unless the user has authorized a commit.

Let the user approve the current patch and the proposed next step in one
reply or decide them separately. Apply only the approvals given. If review
changes the assumptions behind the next sketch, revise it before proceeding.

If the next step repeats an agreed pattern, name the pattern, the affected
cases and the stopping point. If a pending decision determines the next
step, surface that decision and defer the sketch.

## Guardrails

- Do not fill a standard report template or produce a wall of text.
- Do not reproduce the design discussion chronologically or repeat settled
  rationale. Make every decision that materially shapes the implementation
  visible in the code sketch, including decisions believed to be settled.
- Do not manufacture open questions after the sketch shows the design is ready.
- Treat an earlier sketch as satisfying the review only when it covers the
  current implementation boundary and subsequent discussion has not materially
  changed it.
- Challenge a proposed representation when nearby code or an authoritative
  external implementation contradicts the remembered model.
- If the review changes an accepted design document, update that authority
  before implementation.
- After agreement, treat the sketch as the implementation direction. If coding
  requires a material change, stop and discuss it instead of quietly diverging.
