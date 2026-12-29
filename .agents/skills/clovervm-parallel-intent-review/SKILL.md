---
name: clovervm-parallel-intent-review
description: Use at launch for every delegated CloverVM worktree task, including a single worker, research, readiness and prerequisites. Review the implementation boundary before coding and follow authorized delivery.
---

# Parallel Intent Review

Load this skill when another chat delegates a worktree task, even if the
handoff omits the skill name or makes no mention of parallel work. Start by
verifying the worktree and the authorized scope. Research can proceed within
that scope. If the task moves to implementation, use this skill's review gate
in the same chat. Reserve `implementation-readiness-review` for non-delegated
design work.

Make the proposed change cheap for a busy maintainer to accept, redirect, defer,
or reject. This is a compact picture of the intended implementation, not an
exhaustive plan or a claim that all dependencies can be predicted in advance.

## Investigate enough to show the real change

Every parallel task uses its own worktree, including research/readiness work and
prerequisites launched from worker chats. Verify the actual working directory;
a branch in the primary checkout or another task's worktree is not isolation.
If an existing research chat was started in a shared checkout, move the task
and any task-owned edits into its own worktree before implementation, preserving
unrelated work. Implementing an approved sketch does not waive this requirement.

Read current code, applicable instructions, and existing patterns. For Python
semantics use matching CPython sources and bounded probes, with the stdlib skill
where relevant. Test the awkward assumption that could invalidate the proposed
boundary. Some dependencies emerge only during implementation; do not duplicate
all specialist discovery in the coordinator or promise dependency completeness.
Temporary scaffolding, instrumentation, and throwaway prototypes are useful during
investigation, subject to the task's explicit permissions. Keep them identifiable
and separate from production changes; report any remaining repository edits.
Their existence or passing tests does not authorize retaining a production fix.
Preserve unrelated work when cleaning up your own exploratory changes. Before
final review, account for exploratory edits: remove your disposable scaffolding,
preserve useful evidence separately, or explicitly propose retaining it as an
intended production/test change within the agreed scope. Do not silently include
diagnostic edits in the deliverable.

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

## Show the decision before the detail

Normally use a few short paragraphs, with a tiny code sketch when it communicates
more than prose. Lead with the intended behavior and the consequential change
surface. Show:

- the public API or before/after behavior;
- the owning modules/types and main call path, especially any native/managed split;
- the important representation, ownership, fallibility or cache decision;
- known prerequisites, deliberate compatibility limits, and the verification boundary.

Name actual mechanisms. Say “adds an opcode and changes generic loop acquisition”
instead of obscuring that crossing as “uses a shared helper.” Do not bury the
boundary in a long list of semantics or tests. No mandatory full report template,
exhaustive file inventory, or ceremonial questions when the sketch is clear.

## Core and native runtime changes require explicit approval

Parallel implementation does not include core bytecode operations, interpreter
execution machinery, or core code generation changes. New/changed opcodes and
changes to loop acquisition/execution are examples of this boundary. Apply the
gate to the behavior affected, including existing-opcode helpers, continuation
handling and lowering; moving code into a helper does not avoid the gate.
Reading, tests and authorized diagnostic scaffolding in these areas are permitted.

Apply the same gate to new VM-native types, new or changed native layouts, and
VM bootstrap changes, including built-in class or module registration. Name the
concrete additions or changes up front in the readiness sketch. For a native
type or layout, summarize the relevant ownership, tracing, and destruction
behavior.

When crossing one of these boundaries, lead with the change, explain why it is
needed and what remains possible without it, and wait for explicit approval
before implementing it. General launch approval or agreement to an ordinary
task sketch does not supply that exception. Approval of a sketch that prominently
proposes the concrete boundary crossing is sufficient. If the need surfaces
during implementation, stop and bring back a revised sketch for approval.

Also flag material object-model, layout, descriptor or dispatch-policy changes
under project instructions; a local helper is not a reason to hide them.

Every delegated worktree task waits for the human's explicit agreement
before implementation. A simple task gets a shorter sketch, not an
exemption. Honor explicit existing authorization covering the concrete boundary;
routine choices within that boundary need no repeated gate.
If a material assumption fails during coding, stop with evidence and a revised
boundary. Do not silently expand the task or fabricate a missing VM protocol.

Carry the authorized end state into implementation. After implementation and
local verification, follow the
[worker review and delivery workflow](../clovervm-parallel-wave-coordinator/references/worker-review-and-delivery.md).
Agreement to the implementation boundary by itself authorizes reviewed local
changes. Opening a PR requires user authorization. Open it ready for review
by default. Create a draft only when the user asks for one.

## Record decisions made during implementation

Keep brief notes on choices the prompt and approved sketch left open
where a reasonable alternative would materially change the code, tests,
or supported behavior. If you encounter a choice that changes observable
behavior beyond what was agreed or crosses the approved scope, raise it
with the human before proceeding.

Show the full decision table directly in your user-facing implementation
handoff in the worker chat, even when you also send it to the coordinator.

| Choice made | Strongest alternative considered | What tipped the decision |
| --- | --- | --- |
| … | … | … |

Before the final handoff, update any row whose choice or rationale changed
during review. When a probe, regression test, or review finding tipped the
decision, name it in the last column.

Use “None considered” if you did not weigh an alternative. If there were
no consequential choices, say so in one sentence. Omit routine choices.
Call out any choice that repeats policy or machinery already owned
elsewhere. Keep the notes in the thread or scratch files.

For a coordinated wave, prepare the handoff after local review and fixes.
Along with the final decision table (or the one-sentence note that there
were no consequential choices), include the current delivery state, a link
to the worker chat or PR, and any reusable gap with a probe or regression.
The user grants standing authorization to also send this handoff once to the
coordinator named in the launch instructions. Proceed without asking the
user again unless they explicitly suspend report-back. If the messaging tool
requires its own approval or delivery is unavailable, flag that in the worker
chat and leave the complete handoff there for retrieval.

## When a dependency ends this attempt

For wave-based work, a blocked chat can finish discovery successfully while its
goal remains unfinished. Give the user/coordinator a short restart brief:

- original goal, acceptance criteria, and the still-useful implementation idea;
- relevant human decisions, accepted compatibility limits, exclusions and rejected
  approaches, linked to their source and distinguished from agent suggestions;
- blocker, minimal reproducer, expected/actual results and exact revisions/configuration;
- what prerequisite would unblock it, and what remains uncertain;
- links to the old chat, evidence and any preserved draft, plus working-tree state.

Use the restart brief as the coordinator handoff when the attempt is blocked.
Use the same authorization and worker-chat fallback as for a completed handoff.
Do not create a prerequisite chat or close/archive anything on your own.
Never discard partial work to make a blocked chat look complete. Keep essential
evidence retrievable through the next wave; a temporary-file path alone is not
a durable handoff.

A future attempt starts from current main with this brief and access to the old
reasoning. Redo the compact intent review: the previous sketch and its approval
may be stale after prerequisites change the code. Carry forward standing human
constraints and accepted decisions unless superseded; reassess technical
suitability rather than reopening settled choices without new evidence.
