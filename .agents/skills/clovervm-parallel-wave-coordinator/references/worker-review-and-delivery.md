# Worker Review and Delivery

## Review locally before publication

After implementation and required local verification, run four independent,
read-only review subagents in parallel.

- **Correctness** applies `clovervm-correctness-review` to behavior and VM invariants.
- **Performance** checks for regressions in hot paths, allocation, and resource use.
- **Safety** checks ownership, lifetimes, memory safety, and failure handling.
- **CPython compatibility** checks Python-visible behavior against the relevant
  CPython version and the task's accepted compatibility limits.

Give all four reviewers the same complete snapshot of the intended change,
including staged, unstaged, and intended untracked files. Record the base and
file inventory, provide relevant verification evidence, and account for
exploratory edits before taking the snapshot. For Python-visible changes, pass
the selected CPython revision, relevant probes or test results, and accepted
deviations to the compatibility reviewer. Keep the snapshot stable while
reviews run and preserve unrelated changes.

Reviewers reuse verification of that snapshot. The worker runs targeted checks
for gaps found in review and any repository-required reruns. Follow the
repository's shared-host resource controls. If independent review is blocked,
report the missing review and the blocker.

Fix actionable in-scope findings, rerun affected checks, and re-review the
changed behavior and assumptions before declaring readiness. Return material
scope or design decisions to the user. Report the reviewed scope, findings,
verification, and remaining risks. Follow any explicit request to stop on a
finding or before publication.

## Follow an authorized PR through landing

The default end state after local review is reviewed, uncommitted changes.
Implementation agreement alone leaves that delivery gate in place. Before
publishing, require passing local verification and completed local reviews with
actionable in-scope findings resolved, subject to any user-approved exception to
local review. When the user authorizes opening a PR, commit only intended
changes, run repository-required checks at the revision being pushed, and push
the PR branch. Open the PR ready for review by default against the authorized
repository and target branch, then attach it to the chat. Create a draft only
when the user asks for one. Leave a requested draft in that state until the
user authorizes marking it ready. Continue delivery in the same chat.
Authorization to open the PR covers monitoring and merging once the conditions
below are met. Honor explicit instructions to stop before publication or merge.

### Verify review on GitHub before merging

Read the review on the GitHub PR itself, including its findings, inline
discussions, and applicable PR comments. Require positive evidence that the
applicable GitHub review passed for the exact head SHA. A designated automated
review must explicitly report success or no outstanding findings for that SHA.
If human approval is required, confirm that GitHub records the applicable
approval. Local reviews and green CI are separate requirements. A completed
review with no verdict, a comment without a passing verdict, or an empty review
list leaves the review gate pending.

Monitor GitHub review and required CI. Address actionable in-scope findings
and recoverable failures, then rerun relevant local checks. Verify review and
CI for each new head, including after a fix, rebase, or conflict resolution. If
an applicable finding or requested change remains open, or the review verdict
is unavailable or unclear, leave the PR open and report what is pending. Pause
for material scope or design decisions and blockers outside your authority.

Immediately before merging, recheck the target repository and branch, head
SHA, passing GitHub review, and green required CI. Use the normal merge
operation bound to the verified head SHA. Do not use an administrative bypass
or merge based on the repository merely allowing it.

Verify that GitHub reports the PR merged and that the resulting merge revision
is present on the target branch. Report the PR, landed revision, and verification.
