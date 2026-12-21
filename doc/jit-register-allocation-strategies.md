# JIT Register Allocation Strategies and Proofs

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Not started for the proposed allocator proofs. The existing C++ allocator and downstream Lean materializer provide the starting point. |
| Scope | Bundle packing, assignment strategies, termination, successful allocation and transfer derivation |
| Owning layers | Target preparation supplies feasible constraints. Liveness supplies ranges and connections. Allocation assigns bundles and publishes occurrence locations and transfers. Materialization lowers transfers. |
| Validated against | C++ and Lean sources at `aebf5cfc624cdadee9652eced3d5beb58d8a58de` on 2026-12-21 |
| Supersedes | N/A |

The goal is to prove that **every permitted allocation strategy finishes
with a valid assignment** for a supported, feasible input. Changing the cost
model should require no new proof about register allocation.

Start with the mechanisms in [JIT Register Allocation](jit-register-allocation.md).
Prove packing and the operations of the assigner. Give the strategy a choice
among operations whose preconditions the allocator can establish. Derive the
transfers from the finished assignment.

```text
MachineSSA + target constraints
        │  scan live ranges and normalize operand copies
        ▼
ranges, occurrences, reservations and connections
        │  pack bundles, then create one spill set per bundle
        ▼
valid partial assignment ◄──────┐
        │                       │
        ├── strategy chooses ───┘  apply one permitted step
        │
        ▼
complete assignment
        ├── occurrence locations ──────────────► emission
        └── parallel transfers ──► materializer ─► emission
```

The existing [Lean block theorem](../proofs/jit/CloverJIT/BlockProofs.lean)
accepts a supplied schedule and proves that lowering preserves its effect.
The missing upstream argument is why those transfers deliver the values
required at the published operand locations. A proof of the allocation
verifier alone would still leave open whether the allocator can produce
such a result.

## One loop through the allocator

```text
entry(a):
    jump loop(a)

loop(i):
    j = add i, 1
    jump loop(j)
```

Suppose the add reads `i` Early, defines `j` Late and permits register reuse.
The last use of `i` ends where `j` starts. The three original ranges can fit
in one bundle. Assigning it to `x0` satisfies both edges without a move.

| Bundle assignment | Entry edge | Backedge |
|---|---|---|
| `{a, i, j} @ x0` | Identity | Identity |
| `{a, i} @ x0`, `{j} @ x1` | Identity | `x0 ← x1` |

The second row separates two whole ranges. No original range was cut.
Looking only for adjacent pieces of a range would miss the backedge.
Conversely, copying between every pair of consecutive fragments in a
bundle would invent connections based on layout order.

The edge argument at index zero supplies the parameter at index zero on
each trip around the loop. That obligation exists before packing and
survives every split. A bundle lets the allocator choose one location for
several ranges that participate in such connections.

## Input to the proof

Start with a normalized version of [LiveRangeScan](../src/jit/register_allocator_internal.h), before
[initial packing](../src/jit/allocation_bundles.cpp). Keep the following
facts immutable throughout allocation.

| Input | What the proof needs |
|---|---|
| Original range | Stable identity, block, register class and nonempty half-open interval |
| Occurrence | Owner range, structural anchor, minimum coverage and location requirement |
| Instruction constraints | Operand copies, temporaries and clobber reservations |
| Block boundaries | Legal cuts and their corresponding structural transfer points |
| CFG connections | Every edge argument paired with its target parameter by edge and index |
| Target resources | Available locations, physical aliasing, reserved scratch and permitted spill storage |
| Affinities | Opportunities to pack ranges together |

The [scanner](../src/jit/live_range_scanner.cpp) already records edge pairs
as affinities. Retain every pair even when the strategy ignores a merge
opportunity. A mandatory operand relation must likewise survive a failed
merge. Resolve mandatory input reuse before packing as described below.

Within a block the proof needs the effects of instructions on locations.
Use the existing [coverage rules](../src/jit/allocation_problem.cpp).
Write `E` and `L` for Early and Late and `N` for the next Early boundary.

| Occurrence or reservation | Minimum coverage |
|---|---|
| Early use | `[E, L)` |
| Late use | `[E, N)` |
| Early definition or full temporary | `[E, N)` |
| Late definition, including a forwarding definition | `[L, N)` |
| Late clobber | `[L, N)` |

A Late use needs its value available on entry to the instruction. There is
no insertion point between Early and Late. Two touching intervals may
reuse a register there, but the allocator cannot insert a copy there.

The first theorem assumes the scan accounts for all required values,
including those observable at a side exit. Connecting that assumption to
MachineSSA requires a separate proof of scanning, forwarding and recovery
uses. The current scanner rejects unsupported Snapshot consumers. A future
spill policy must establish that recovery can find every observable value
before allowing a spill across such a point.

## Normalizing operand copies

**Eliminate `SameAsInput` before bundle packing.** The backend can describe
a destructive operation by naming the input whose register the result
must reuse. Preparation translates that request into ordinary occupancy
and an operand copy. The assigner sees only `AnyLocation`, `AnyRegister`
and `FixedLocation` as location requirements.

The [current scanner](../src/jit/live_range_scanner.cpp) records a
`SameAsInput` affinity and an ordinary register result. An affinity alone
cannot enforce reuse when the merge fails or a later split separates the
ranges. Follow [Fallin's reused-input rewrite](https://cfallin.org/blog/2022/06/09/cranelift-regalloc2/)
and make the copy obligation independent of coalescing.

### One destructive add

Take `b = add a, c` with a Late result that must overwrite Early input
zero. Leave MachineSSA unchanged. In the allocation problem, give the
result's register the following roles.

```text
                     before add       Early           Late
location of b        receive a        read a          define b
location of c                         read c
```

1. Start the result's register occupancy at Early. Its minimum coverage
   is now `[E, N)`. The SSA result still becomes available at Late.
2. Replace this use of `a` with a read at the incoming transfer boundary.
   If this was its last use, its range can end there. Keep the original
   range live for any other use, including recovery of the old value.
3. Record a copy from that source to the register assigned to the result.
   Bind input zero of the add to the destination. Other occurrences of
   `a` retain their own bindings.

For `a @ x0`, `c @ x1` and `b @ x2`, the transfer supplies `x2 ← x0`.
The add reads `x2` and `x1` and writes `x2`. If the old value dies and
both ranges receive `x0`, the transfer disappears. Packing the ranges
together is optional. There is no special restriction on splitting them
apart beyond ordinary minimum coverage.

### One copy obligation, two destinations

```lean
inductive CopyDestination where
  | fixed (reg : Register)
  | result (id : InstructionId)

structure OperandCopy where
  source      : BoundaryRead
  operand     : OperandAnchor
  destination : CopyDestination
```

**Both kinds of operand copy read at the incoming boundary**, before any
transfer at that point takes effect. If a range splits there, the source
is the fragment ending at the boundary. A copy alone imposes no use on
the outgoing fragment. Other uses and recovery obligations still determine
whether the source must remain live.

The operand anchor identifies the exact input to redirect, even when
two operands name the same value.
Resolve the destination once and use it for both the transfer and the
published operand binding.

| Request | Destination | What protects the destination |
|---|---|---|
| `FixedOperandCopy(x1)` | `x1` | Early operand reservation followed by the required Late clobber |
| Result reuses input zero | Result's assigned register | Result occupancy covering Early and Late |

An Early reservation must exclude unrelated reads of the overwritten
register while allowing an identity copy. A Late clobber alone cannot
protect an unrelated Early use. Reject incompatible simultaneous demands
during preparation. Prove that normalization preserves local feasibility
and delivers the original input bits without destroying any live-through
value. This includes checking the timing of any recovery use.

## A valid partial assignment

The Lean sketches describe proposed interfaces. They omit indexing and
representation details.

```lean
structure Fragment where
  source : LiveRangeId
  span   : Interval

structure Bundle where
  fragments : List Fragment
  location  : Option Location

structure State where
  bundles : List Bundle
```

A fragment inherits occurrences from its original range. Packing keeps
their identities. Splitting changes which bundle covers them. Neither
operation rewrites an SSA definition.

`Valid p s` requires all of the following.

1. Each original range is covered exactly once, without gaps or overlap.
   Bundles and fragments are nonempty.
2. Fragments in one bundle have compatible register classes and pairwise
   disjoint intervals.
3. Exactly one fragment covers each occurrence's entire minimum interval.
   Each cut inside an original range admits a transfer at that boundary.
4. Each assigned bundle satisfies its normalized requirements. Respect
   the register reservations introduced by operand copies.
5. Simultaneously occupied locations for distinct live values cannot alias.
   Include temporaries, clobbers and spill storage in this check.
6. After packing, every descendant bundle belongs to its parent's spill
   set. All fragments in the set remain pairwise disjoint, including
   fragments now in different bundles.

An unassigned bundle can require `x0` at one use and `x1` at another.
It is valid. It cannot be placed as a unit. The current
[constraint splitter](../src/jit/location_constraint_splitter.cpp) handles
this before the worklist loop. The proof can use the same split operation
during both phases.

## Packing and assignment

Begin with one unassigned bundle per range. Prove that the singleton
construction is valid and each accepted merge preserves validity.
Process a finite sequence of affinities, skipping rejected or redundant
merges. The strategy may order these requests using loop depth or expected
copy cost. Packing ends before assignment starts.

### One spill set per packed bundle

After the last merge and before the first constraint split, give each
packed bundle a distinct spill set. Record the mapping from original
`LiveRangeId` to `SpillSetId` once. Every split partitions existing
fragments, so every child inherits the same set. No later step merges
bundles from different sets.

This is where non-overlap matters even when a packed bundle has
incompatible requirements. Splitting can separate the requirements
without introducing overlap. All descendants can therefore use the same
abstract stack location at different times. One set can contain several
SSA definitions, each of which may need its own store.

### Assignment steps

The [C++ assigner](../src/jit/register_assigner.cpp) probes locations,
selects conflicts and requeues work. Model one complete decision at a time.

| Step | Required evidence | Effect |
|---|---|---|
| Place | The location satisfies the bundle and conflicts with no reservation or assignment | Assign the selected bundle |
| Split | An unassigned bundle partitions into at least two valid nonempty children | Replace it with the unassigned children |
| Evict and place | All conflicting occupants rank strictly below the incoming bundle and removing them permits placement | Unassign those occupants and place the incoming bundle atomically |

Eviction alone is not a step. Otherwise a strategy could repeatedly remove
and replace an assignment.

**Spilling is ordinary placement.** For a bundle in set `S`, the strategy
may choose `spill(S)` when every fragment permits that storage, including
at recovery points. This completes the assignment. A register requirement
can still force a split. A fixed frame location remains distinct from
allocator-owned spill storage.

Assign physical stack slots separately, only for sets that need storage.
Protect each stored value across intervening register fragments, including
the gaps covered by [store elimination](#eliminating-redundant-stores).
Reserving the whole packed bundle's extent is sufficient. Different sets
may share a physical slot only when their reservations do not interfere.
Reusing a slot based solely on the fragments assigned to the stack could
overwrite a copy the next reload depends on.

### Strategy interface

```lean
structure Strategy (p : Problem) where
  choose : (s : State) → Reachable p s → Unfinished s → PermittedStep p s
```

A strategy can prefer a register, evict several occupants, choose a split
boundary or favor an inexpensive spill. The proof quantifies over those
choices. A concrete implementation must return a permitted decision in
finite time. An executable fallback would let a heuristic suggest a
candidate and leave legality checks and progress to the allocator.

Prove that a permitted step exists **independently** of assuming a strategy
exists. Otherwise the theorem about every strategy could hold vacuously.
Start with reachable states. Whether validity alone suffices is open.

## Termination independent of cost

Eviction is the backtracking step. It can undo several placements but
cannot undo a split. Separate the argument into two parts.

1. **Only finitely many splits are possible.** Packing is over. Every
   split strictly refines the partition, even when it separates whole
   ranges without cutting an interval. Assignment never merges children.
2. **Each fixed partition admits only finitely many decisions.** Count
   pending bundles at each structural rank, highest first. Placing one
   bundle decreases its count. Any evicted bundles reappear strictly
   lower down, so the first changed count decreases.

An infinite run would eventually have a last partition and then require
an infinite descending sequence of rank counts. This rules out cycling
even if the strategy never voluntarily chooses another split. Successful
completion additionally needs [local progress](#progress-for-any-selected-requirement)
and a legal operation for every bundle outside that local model.

### A measure for the assigner

Let `L` be the sum of original range lengths in discrete liveness positions.
Count overlapping ranges separately. Each nonempty bundle owns at least
one unit of this coverage, so there are at most `L` bundles.

Order states lexicographically by the following pair, smaller first.

```text
( L − number of bundles,
  multiset of ranks of bundles still awaiting assignment )
```

Use the well-founded multiset order in which replacing one element by any
finite collection of strictly smaller elements decreases the multiset.

- A split increases the bundle count. Child ranks can change arbitrarily.
- Placement in a register or on the stack removes one pending rank.
- Evicting ranks `{8, 8, 6}` to place rank `9` replaces one pending `9`
  with those three ranks. The sum increases, yet the multiset decreases.

No merge is allowed in this phase. Between splits, keep ranks stable and
use a well-founded strict ordering. Worklist order, probe order and the
estimated benefit of a move can change at every step.

[Fallin's account of regalloc2](https://cfallin.org/blog/2022/06/09/cranelift-regalloc2/)
describes progress using lower-weight evictions and decreasing weights
on splits. CloverVM compares the incoming weight with the maximum weight
of its conflicts. Its [weight calculation](../src/jit/allocation_bundles.cpp)
can increase when a split removes a long stretch without uses. The first
component of the measure permits that increase.

Use structural rank to decide whether an eviction is permitted. Use
spill weights to choose among permitted decisions. The strategy can
change those estimates after every decision without affecting termination.
Whether this separation improves allocation quality remains an empirical
question.

## Why termination alone is insufficient

The backend should supply jointly feasible constraints for each instruction.
The intended allocator must then finish without returning
`RequiresSplittingOrSpilling` for supported inputs. Returning an error is
a terminating computation, so the decreasing measure alone does not
establish this contract.

Consider one instruction with two registers and three distinct requirements.

| Requirement | Coverage | Partial assignment | Feasible assignment |
|---|---|---|---|
| Input | `[E, L)` | `x0` | `x0` |
| Result | `[L, N)` | `x1` | `x0` |
| Temporary | `[E, N)` | Unassigned | `x1` |

Assume all three require a register, the result may reuse the input, and
these intervals are already minimal. The partial assignment is valid.
The temporary fits nowhere. Equal ranks would prevent eviction, and no
interval can be split. This is a counterexample to giving all ordinary
minimal fragments equal rank and relying on strict eviction alone.

Give a minimal full-instruction requirement higher rank than a flexible
half-instruction requirement. The temporary can now evict the input from
`x0`, and the input can share `x1` with the result. A normalized destructive
result gets the same full-instruction rank when reduced to minimum coverage.

The proposed order, highest first, is minimal fixed requirements, flexible
minimal full intervals, flexible minimal half intervals, then bundles that
can split or spill. For interchangeable registers, a full interval needs
a register free of fixed reservations in both halves. Each half interval
then competes only for capacity in its own half. Extending this argument
to every reachable state still requires a proof of normalization and a
fallback for the lowest rank.

### Local feasibility in three bounds

The proposed Lean model covers one instruction and one class
of interchangeable, non-aliasing registers. Check fixed demands for
conflicts first. Reserve their locations in the relevant phases, including
fixed demands still awaiting placement. Include clobbers as reservations.
Let `A` and `B` be the sets left available Early and Late respectively.

Count the remaining independent, register-required intervals after
normalization. Count a shared requirement once even if several operands
read it. Include requirements already assigned. Let `e` count Early-only
intervals, `l` Late-only intervals and `f` full intervals. Each flexible
requirement accepts any register in the class available for its duration.

```text
f + e ≤ |A|
f + l ≤ |B|
f     ≤ |A ∩ B|
```

These bounds are necessary because simultaneous requirements need
distinct registers and a full interval keeps one register throughout.
For sufficiency, pick any `f` distinct registers in the intersection.
Remove them from both sets. The first two bounds leave enough registers
to assign each half independently. If operands have different subsets
of eligible registers, this counting argument alone does not apply.

### A call with no register free throughout

Consider a three-register target. The call takes a fixed operand copy in
`x1` and an ordinary fixed Early argument in `x2`. It clobbers `x1` and
defines its result in `x0` Late. The result itself reserves `x0`.

| Register | Early | Late |
|---|---|---|
| `x0` | Free | Result |
| `x1` | Argument copy | Clobber |
| `x2` | Argument | Free |

One additional value required in a register throughout the call gives
`f = 1` and `e = l = 0`. Both phase counts pass. But `A = {x0}` and
`B = {x2}` have empty intersection. There is no transfer point inside
the call. Adding a register free in both phases makes the case feasible.
If the value can instead stay on the stack throughout, it contributes
nothing to `f`. Test all three cases in Lean.

### Progress for any selected requirement

Existence of a complete placement does not by itself justify an arbitrary
worklist order. Take any valid partial assignment satisfying the input
bounds and select any pending minimal register requirement.

- **Fixed.** Its register cannot conflict with another fixed demand or
  clobber in the required phases. Any conflicting flexible occupant has
  lower rank.
- **Full.** At most `f − 1` other minimal full requirements occupy the
  intersection. Choose a remaining register. Both halves may have
  occupants, but all conflicts have lower rank.
- **Early.** At most `f + e − 1` other minimal full or Early requirements
  occupy `A` during Early. Choose a remaining register. A Late occupant
  does not conflict. The Late case follows by exchanging the phases.

Place directly or evict all lower-ranked conflicts and place in one step.
This argument permits any pending requirement to go first. To lift it
to bundles, prove that every other pending bundle admits a legal split
or stack placement, and that every remaining indivisible register demand
is represented in these counts. In particular, distinguish mandatory
full coverage from two half intervals packed together by choice.

### Local backtracking bound

Start the local proof after all fixed reservations are in place.
First prove the three bounds equivalent to existence of a
complete flexible placement. Then prove that any pending flexible
shape has a register where placement leaves a valid state. Placing a
full interval removes exactly the conflicting halves. Each removed half
becomes pending again.

```text
remaining = 3 × pending full + pending Early + pending Late
```

Finally, prove that this count strictly decreases for every choice
of register for a pending shape. A full placement can requeue at most
two halves. A half placement cannot evict anything. These coefficients
bound local backtracking independently of the strategy's costs. A global
bundle can evict occupants at many instructions, so the local bound does
not replace the global multiset argument.

### Values that survive an instruction

The [allocator tests](../tests/test_jit_register_allocator.cpp) distinguish
two cases that currently produce the same error.

- `RejectsRegisterPressureWithoutSplitting` supplies one register for two
  distinct simultaneous register inputs. This violates local feasibility.
- `RejectsSpillCarrierWithObservableCallOperand` needs the argument in a
  register Early and after the call. The call defines `x0` and clobbers
  `x1`. Preserving a stack copy while supplying a register operand would
  require support beyond the current carrier policy.

A fallback based on splitting down to individual instructions therefore
needs a precise storage contract. It must be possible to preserve every
live-through value, supply any required operand copies, and recover all
observable values. A single location per fragment may need to be augmented
by a temporary copy. The target's local feasibility check must include
all simultaneous requirements. General spilling and destructive-input
fixups remain [open work](jit-register-allocation-progress.md).

## Publishing the result

For a complete assignment, derive transfers once from final fragments
and the immutable input. This would remove the incremental remapping in
[the splitter](../src/jit/bundle_splitter.cpp). The proof needs three rules.

1. For each original range, order fragments by position. Connect adjacent
   pieces at their common boundary. Include fragments with no occurrences,
   such as a spill carrier between two register uses.
2. For each CFG edge, connect each argument's exit location to the
   corresponding parameter's entry location. Preserve duplicate argument
   positions. Omit identity copies and group the rest in parallel.
3. Resolve each [operand copy](#one-copy-obligation-two-destinations)
   against the final assignment. Publish its destination for that operand
   only. A result destination uses the fragment covering the definition,
   even if a later split moves the result elsewhere.

### Eliminating redundant stores

During transfer derivation, walk the fragments of each original live
range in order. Suppose `S` is its spill set's abstract location.

```text
Fragment         F1       F2       F3       F4       F5
Assignment       x0       S        x1       S        x2
Incoming move             S ← x0   x1 ← S   S ← x1   x2 ← S
Decision                  store    reload   omit     reload
```

The reload into F3 leaves `S` and `x1` equal because no transfer at
that point overwrites `S`.
If neither the value nor the contents of `S` change, the store on entry
to F4 would write back the same value. Omit that transfer. Keep all five
fragments and their assignments unchanged.

Carry this fact through register-to-register splits of the same value.
Clear it at a value-changing definition or any possible overwrite of
the slot. Start each original range with no inherited fact. In the
[loop example](#one-loop-through-the-allocator), loading `i` from `S`
does not establish that `S` contains `j` after the add, even if both
definitions share a register and a spill set.

The proof compares the outgoing state with and without the store.
The incoming slot must already hold the value required there after
the parallel transfer. Check this against all writes at the point.
When the fact is unknown, retain the store. The assigner never needs
to track extra copies.

### One parallel transfer set per point

Collect all transfers at each `TransferPoint` in **one parallel set**.
Every source reads the incoming state. All destinations take effect
together. An empty set needs no schedule entry.

Suppose a call needs `a` in `x1` and the allocator spills `a` from `x2`
across the call. The [current publication path](jit-register-allocation-materialization.md#publishing-transfers-after-assignment)
first stores `x2` and then reads the new slot for the fixed copy.
With an incoming boundary read, publication produces the combined effect
directly.

```text
before call    { stack[0] ← x2, x1 ← x2 }
```

The same rule handles a destructive input. If `a @ x0` must reach
`b @ x2` while another input moves from `x2` to `x0`, the two transfers
form a parallel swap. Delaying the read of `x0` would lose `a`.

For each set establish that destinations agree on their source where
they alias and that untouched live values survive. Use the materializer's
[backwards provenance](jit-register-allocation-materialization.md#tracing-a-destination-back-to-its-origin)
to state which incoming location supplies each required outgoing value.
The materializer still composes sets from distinct points when no
instruction separates them. For example, the selected edge reads the
state produced by block exit. A proof for each edge establishes
the next block's entry assumption, including on backedges.

### A forwarded definition across two splits

The `ForwardedDefinitionAcrossTwoSplits` [regression test](../tests/test_jit_register_allocator.cpp)
illustrates why the schedule and the occurrence lookup need a joint theorem.

```text
a = parameter      x0
                   x1 ← x0
b = guard a        x1
                   x0 ← x1
return b           x0
```

The guard forwards one live range. The return names `b`, whose published
result is `x1`. The return therefore needs an override to `x0` even though
the original range started in `x0`. Comparing against `a` would drop the
override and [lookup](../src/jit/allocation_publication.h) would read
`x1`. Correct copies alone cannot establish the required operand assignment.

## Proof and verification boundary

| Claim | Evidence to establish |
|---|---|
| Normalization | Operand copies enforce fixed and reused inputs, preserve feasibility and leave live-through values available. |
| Packing | Singleton construction and each merge preserve validity. A finite affinity pass finishes. |
| Preservation | Each decision preserves validity, including non-overlap across every spill set's descendants. |
| Termination | Each decision decreases the measure. Deferred slot allocation finishes. |
| Progress | Every reachable unfinished state for a feasible input admits a permitted decision. |
| Completion | Every permitted strategy finishes with all bundles assigned and constraints satisfied. |
| Spill storage | Physical slots respect spill-set reservations. Omitting a redundant store preserves the transfer effect on reachable states. |
| Publication | Each timed operand and recovery use receives its required value. Each edge establishes the successor's parameter contract. |

These claims remain open. Extend the [axiom audit](../proofs/jit/CloverJIT/Audit.lean)
to check the three proposed local theorems alongside the materializer claims.
Then connect normalization, legal cuts and spill eligibility to the local
theorem for every reachable bundle state.

For C++ correspondence, replay the same packing and assignment decisions
in Lean and C++ and compare fragment coverage, occurrence assignments and
transfer effects. Include rejected steps, repeated splits, multiple
evictions, duplicate arguments and swapped loop parameters. Check both
a redundant store after a reload and a required store after a new
definition in the same spill set. Independent strategies can legitimately
choose different registers. Comparing the same decisions isolates
differences in the mechanisms.

The existing [materializer differential tests](jit-register-allocation-materialization.md#differential-tests-for-the-materializer)
begin downstream of this comparison. Neither differential suite would
constitute a proof of C++ equivalence. The scan from MachineSSA and the
target's instruction contracts also remain separate from the allocator
theorem.
