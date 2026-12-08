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
the review gate. When the user authorizes opening a PR, commit only intended
changes, run repository-required checks at the revision being pushed, and push
the PR branch. Open and attach the PR against the authorized repository and
target branch. When delivery includes landing, mark a draft PR ready for review
and continue in the same chat. Authorization to open the PR covers monitoring
and merging once the conditions below are met. Honor explicit instructions to
stop before publication or merge or to leave the PR in draft.

Watch GitHub review and required CI for the current PR head. Address actionable
in-scope findings and recoverable failures. After changes, review affected
differences, rerun relevant local checks, and verify review and required CI again
on the new head. A rebase or conflict resolution that changes reviewed content
also requires this revalidation. Pause for material scope or design decisions,
an explicit stop, or a blocker the worker cannot resolve within its authority.

Merge only after confirming that review has passed and required CI is green for
the current head. Immediately before merging, confirm the PR still targets the
authorized repository and branch. Use the repository's normal merge rules and
bind the merge to the verified head.
Verify that GitHub reports the PR merged and that the resulting merge revision
is present on the target branch. Report the PR, landed revision, and verification.
