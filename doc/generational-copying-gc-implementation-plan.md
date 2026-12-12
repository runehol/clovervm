# Generational Copying GC Implementation Plan

| Field | Value |
|---|---|
| Document type | Implementation plan |
| Status | Accepted |
| Implementation | The VM runs full tracing collections at stable addresses. Moving collections remain isolated. |
| Scope | Incremental transition from deferred refcounting to tracing and moving collection, including scanning, rewriting, barriers, and a collector model for Lean proofs |
| Owning layers | Memory manager owns collection; runtime layouts and root publication supply precise mutable references; mutator store paths own barriers |
| Validated against | Stable heap, native roots and VM safepoint collection (2026-12-12). |
| Supersedes | N/A |

The target architecture is described in
[Generational Copying GC Design Notes](generational-copying-gc.md). This plan
starts production tracing with **full, non-generational, non-moving collections**.
At each collection, trace the entire reachable graph from roots and sweep all
collectible stable slabs. Every reachable owner is scanned, so this mode needs
no generational write barriers or remembered sets. It still needs complete
root coverage, weak repair and native teardown before storage reuse.

Tracing controls object lifetime. Remove the remaining RC interfaces before [full moving collection](#9-enable-full-moving-collection).
Stage 9 keeps the full graph walk and evacuates all movable spaces. The
[generational rollout](#10-introduce-generational-collection) adds barriers
and remembered owners when minor collections begin skipping old owners.
See [stable heap and weak repair gaps](gc-stable-heap-and-weak-repair-gaps.md)
for the remaining lifetime checks and the history of the RC cache defect.

`Instance` already reports its full extent
from its current shape's inline capacity while retaining lazy initialization
and an auxiliary initialized-slot count. Concrete construction helpers use
`allocation_size_for(...)`; existing-object queries use
`object_size_in_bytes(...)`. Those changes do not implement tracing or movement.

## Working Runtime Stages

A checked item has passed its required verification. The checklist distinguishes
production behavior from isolated fixtures. **Stage 6 is active and remains
open.** The [forward route](#current-stopping-point-and-forward-route) gives the dependency
order for the remaining work.

### Stage 1. Ordinary reference spans

- [x] Resolve ordinary reference spans from native layout descriptors and use
  them in RC reclamation. Verify lazy initialized prefixes and variable-size
  layouts. [Stage details](#1-resolve-ordinary-reference-spans)

### Stage 2. Strong slot visitation and rewriting

- [x] Enumerate initialized tagged and raw reference cells and verify
  collector-only rewriting in controlled tests.
  [Stage details](#2-enumerate-and-rewrite-strong-slots)

### Stage 3. Custom layouts and weak repair primitives

- [x] Separate managed-reference release from native resource destruction.
- [x] Audit layout references and scan custom owned storage, including code,
  shapes and tagged compiled constants.
- [x] Enumerate and repair individual weak units in tests, including shape
  backlinks and the original isolated weak cache callbacks. Stage 8 replaces
  the cache callbacks with strong scanning.
  [Stage details](#3-cover-custom-layouts-and-weak-references)

### Stage 4. Mutable roots and callback contracts

- [x] Expose scoped native, published interpreter, thread and VM persistent
  root cells. Expose canonical builtin classes for strong tracing.
- [x] Use the linked initialized-frame walker for production RC reclamation
  after #199. Verify safepoint accumulator reload and native re-entry.
- [x] Land the three scoped callback fixes in #200 on main. Operator fallback
  and module registration reload their existing cells. C dictionary set and
  contains have tested managed paths.
- [x] Migrate native stack-local owners to [Root<T>](../src/memory/root.h)
  with an explicit thread. Keep scoped registrations for existing writable
  cells across interpreter re-entry.
- [ ] Audit root coverage for every execution path admitted to tracing
  reclamation, including borrowed references across callbacks.
- [ ] Define and verify writable roots, reloads and address stability for
  native paths admitted to movement. Review compiled root publication and
  restoration before enabling compiled movement.
  [Stage details](#4-publish-mutable-roots)

### Stage 5. Header and remembered-set groundwork

- [x] Establish generation, mobility and forwarding representations. Test
  remembered-owner recording, deduplication, handoff and reset in isolation.
  [Stage details](#5-header-and-remembered-set-groundwork)

### Stage 6. Read-only tracing on the live heap

The original verifier ran before RC reclamation. Stage 8 moved the marking
checks to the tracing build. Observer-only polls mark stable slab scratch
bitmaps and repair weak links while leaving allocation state unchanged.

- [x] Trace a committed interpreter poll before RC. Verify suspended native
  initializer handles and interpreter frames, and exclude a detached
  positive-count cycle. The initial slice passed 9 focused tests and
  2,559 full Debug tests. [Initializer trace test](../tests/test_native_module_build.cpp)
- [x] Trace a scoped native root and its child while registered. Verify both
  disappear from the marks after registration ends.
  [Scoped root test](../tests/test_scoped_root.cpp)
- [x] Trace both pending exception representations at the handler-selector
  poll. Verify the ordinary exception and its payload, and the compact
  StopIteration payload with the superseded object unmarked.
  [Pending exception tests](../tests/test_persistent_roots.cpp)
- [x] Trace a VM-owned builtins module and its child, then verify both disappear
  from the marks after restoring the original VM field.
  [VM root test](../tests/test_vm_persistent_roots.cpp)
- [x] Trace a canonical immortal class and its MRO with the public binding
  deleted. Verify both mark checks fail when canonical seeding is disabled.
  [Canonical root test](../tests/test_builtin_class_roots.cpp)
- [x] Trace a committed poll requested by allocation pressure. Follow the
  code object's strong constant. In the RC fixture, skip the borrowed cache
  guard and the unrooted allocation. Verify both cells retain their original
  values.
  [Allocation-requested trace test](../tests/test_gc_mark_phase.cpp)
- [x] Trace the initialized inline prefix of a partially initialized
  `Instance`. Check the live value after a deleted slot, the scan count and
  both extents. Verify that shortening the scan loses the live value's mark.
  [Instance trace test](../tests/test_gc_mark_phase.cpp)
- [x] Trace a shape's class, latent descriptor name and strong successor at a
  committed poll. A weak backlink alone leaves the predecessor unmarked.
  The forward transition retains its target.
  [Shape transition trace test](../tests/test_gc_mark_phase.cpp)
- [x] Trace a list after backing replacement. Verify the replacement's cell
  count and extents, mark both elements, and leave the retired backing
  unmarked. Suppressing backing traversal loses both element marks.
  [List backing trace test](../tests/test_gc_mark_phase.cpp)
- [x] Trace instance properties after the first overflow allocation and after
  growth replaces the four-slot backing with eight slots. Verify that all
  properties read back after each poll and that the retired backing remains
  unmarked. Suppressing overflow traversal loses the overflow value marks.
  [Instance overflow trace test](../tests/test_gc_mark_phase.cpp)
- [ ] Audit the remaining layout coverage against the tracing cache contract.
  Keep raw cache fields out of the RC verifier. Exercise their strong edges
  in the stage 8 tracing build.
- [ ] Complete the supported live-heap root and layout audits, including
  reachable-slot and extent checks where the layout contract requires them.
  [Stage details](#6-exercise-tracing-without-reclaiming-through-it)

### Stage 7. Isolated evacuation and model coverage

- [x] Exercise copying, forwarding, strong and weak repair, and source
  disposal in synthetic and real-layout fixtures without live VM movement.
- [x] Verify abstract strong closure and full and young evacuation with the
  Lean model and executable differential harness.
- [x] Use `StableHeap` for non-moving copies. Verify weak repair before slot
  reuse in [one slab](../tests/test_gc_real_layout_evacuation.cpp#L354) at
  `96b08b60`.
- [x] Enumerate dead allocated slots without publishing the sweep result.
  [Allocator tests](../tests/test_heap.cpp#L283) passed alongside the full
  Debug check (2,590 tests).
- [x] Align ordinary and oversized slab mappings to 64 KiB.
- [x] Recover the owning slab from a managed object start via a backpointer.
- [x] Replace RC slab lookup with the backpointer and remove `SlabAddressRegistry`.
- [x] Prepare selected stable heaps in [StableSpaces](../src/gc/stable_spaces.h).
- [x] Store the scratch bitmap and collection participation flag inline on
  each slab. Verify cleanup and reuse across collections.
- [x] Mark and sweep across multiple slabs. Verify evacuation into existing
  holes, newly acquired slabs and oversized mappings over successive collections.
- [x] Verify [immortal owner repair](../tests/test_gc_real_layout_evacuation.cpp#L549)
  and [native destruction before slot reuse](../tests/test_gc_real_layout_evacuation.cpp#L627)
  for real shapes and code objects in isolation. Broader teardown cases remain
  in the [retirement checklist](gc-stable-heap-and-weak-repair-gaps.md#8-finish-native-teardown-before-slot-reuse).
  [Stage details](#7-implement-evacuation-against-a-test-heap)

### Stage 8. Full non-generational tracing at stable addresses

- [x] Compare RC and tracing in separate builds during bring-up.
- [x] Allocate collectible objects in `StableHeap` and
  immortals in `BumpHeap`.
- [x] Trace published VM and thread roots through reachable immortal and
  stable owners. The [root coverage audit](#stage-6-read-only-tracing-on-the-live-heap)
  remains open.
- [x] Scan all eight inline-cache families [strongly](../src/bytecode/code_object_strong_slots.h)
  from the first fill. Code objects expose no weak cache units.
- [x] At committed safepoints with a test observer, finish deferred weak
  repair after strong closure. Preserve a predecessor discovered later
  through a strong transition, then clear the backlink when that path disappears.
- [x] Share native destruction with VM shutdown and verify retirement before
  slot reuse [across two isolated heaps](gc-stable-heap-and-weak-repair-gaps.md#8-finish-native-teardown-before-slot-reuse).
- [x] At an explicit VM collection, retire dead objects across all heaps
  before publishing free slots.
- [x] **8g.1** Share a fixed allocation budget across stable heaps and verify
  pressure-triggered collections with a test budget at committed polls.
- [x] **8g.2** Enable automatic collection at the default 4 MiB budget in
  tracing builds. Require an explicit safepoint action. Forced mode requests
  collection on the first poll and re-arms it after each poll.
- [x] Root test fixtures across managed re-entry and drop roots before
  testing reclamation. Verify [cross-heap cycle reclamation, repeated slot
  reuse and forced sweeps](../tests/test_gc_mark_phase.cpp).
- [x] **8h** Verify [cache-only targets survive VM sweeps](../tests/test_gc_mark_phase.cpp#L616).
  Each cache family retains a distinct validity cell. Invalidating the
  function-call guard causes a miss. Clearing the caches makes all eight
  cell slots and the function slot reusable after the next collection.
- [x] **8i** Accept the [isolated retirement test](../tests/test_gc_real_layout_evacuation.cpp#L632)
  as coverage for exactly-once destruction across sweep, slot reuse and
  shutdown. VM collection and shutdown share the same sweep and destructor.
- [x] Run the local Debug `check` target independently in both builds.
  RC passed 2,640 tests. Tracing passed 2,622 with 38 skips.
- [x] **8j.1** Make stable tracing unconditional and remove the build switch
  and collector-specific test selection. The default Debug check passed
  all 2,625 tests after retiring the 38 previously skipped cases.
- [x] **8j.2** Delete the zero-count table (ZCT), deferred reclamation driver
  and store paths that returned candidates for the ZCT.
- [x] **8j.3** Remove direct retain and release calls outside ownership
  wrappers. Mark managed stores and backing replacements for write barriers.
- [x] **8j.4** Simplify ownership wrappers.
- [x] **8j.4b** Remove `Owned` and `OwnedHeapPtr`. Use members in scanned
  heap storage and explicit roots for locals that must survive collection.
- [ ] **8j.5** Remove `TrackedBump` and `ThreadLocalHeap`.
- [ ] **8j.6** Clean up header lifecycle fields and release descriptors.
  [Stage details](#8-transfer-lifetime-authority-to-tracing)

### Stage 9. Full moving collection

- [ ] Admit the first movable layouts and execution paths. Verify writable
  roots, alias reloads, identity, hashing and raw-address contracts.
- [ ] Audit in-progress JIT compilation for safepoints and replace the
  general pinning assumption in `CompilationSession::retain_and_pin_value()`.
  See the compiler root audit in [stage 9](#9-enable-full-moving-collection).
- [ ] Route admitted allocations to a moving heap. At every collection,
  evacuate all moving sources, mark all reachable stable objects and scan
  reachable immortals. Keep the full graph walk free of generational barriers.
- [ ] Finish weak repair and native retirement before source reuse. Verify
  repeated forced movement with poisoned or released source storage.
  [Stage details](#9-enable-full-moving-collection)

### Stage 10. Generational collection

- [ ] Define remembered-owner publication, thread handoff and retirement
  across full collections. Test dead, surviving and forwarded owners together.
- [ ] Wire strong and weak old-to-young stores. Compare coverage against an
  exhaustive scan before enabling minor collections.
- [ ] Introduce a nursery and immediate promotion. Verify successive minors
  against the full collector and measure store costs, pauses and retention.
  [Stage details](#10-introduce-generational-collection)

### Stage 11. Broader coverage and transition cleanup

- [ ] Widen layout and execution coverage after each admission audit.
- [ ] Remove obsolete header fields and RC-specific backing cleanup.
  [Stage details](#11-expand-coverage-and-retire-transitional-machinery)

## Collector Boundary

Keep the collection algorithm separate from Python semantics, interpreter frame
formats, tagged-pointer encoding, and slab mechanics. The runtime adapter
supplies the operations the algorithm requires:

```text
CloverVM adapter
    enumerate mutable roots
    enumerate strong and weak object slots
    read layout and generation
    reserve destination storage
    copy initialized state
    read and write forwarding state

Collector algorithm
    full stable collection: mark from roots to strong closure
    full moving collection: evacuate all moving spaces and mark stable survivors
    later minor collection: evacuate from roots and remembered owners
    finish deferred weak repair after strong closure
    retire dead allocations before publishing reusable storage

Mutator integration
    allocation policy
    ownership operations
    generational write barriers from stage 10
    safepoints and root publication
```

This is a responsibility boundary, not a commitment to virtual dispatch or a
large heap framework. Agree the concrete interface when its first consumer is
implemented, following existing low-overhead runtime patterns. The algorithm
must also run against a small test heap without constructing a VM.

The template interface and concrete test-heap/CloverVM sketches are in
[Isolated Collector and Heap Adapter](gc-collector-heap-adapter.md). The initial
slice is non-moving strong closure over explicit roots; it is implemented in
`src/gc/`, with both synthetic and real-object tests.
It does not depend on completing interpreter frame maps and does not enable
production tracing or evacuation.

The collector model and the production algorithm should expose corresponding
state transitions. Lean proofs establish properties under explicit adapter
assumptions; they do not by themselves verify the C++ adapter.

### Byte-Copy Direction and Immediate Sequence

Real-object evacuation uses generic `std::memcpy`, not C++ copy construction or
per-native-layout relocation constructors. Query source layout, reserve its
allocated extent, and copy its copy extent; then prepare destination state,
publish forwarding, and repair traced references. The existing per-layout
checklist covers self/interior pointers and other address-dependent state.

Current RC-backed member wrappers temporarily prevent the C++20 implicit-lifetime
guarantee for some copied records. This limitation is explicitly accepted for
the memcpy implementation, not permission to break RC ownership. Replace those
representations and enforce compile-time trivial-copyability checks for admitted
movable records at the RC-wrapper cutover, rather than building a temporary
relocation-constructor system.

Completed preparatory slices include **5a: generic byte copying tested on exact
Float** and **5b: dynamic extents and copied-reference repair**. **5c: admission
and real-adapter readiness** is partially implemented, as detailed in the
[copying-adapter sequence](gc-copying-adapter-readiness.md#follow-up-slices-proposed-for-review).
These labels are local to that investigation, not implementation-plan stage
numbers. Byte-copy fixtures leave sources unchanged. Separate raw-space
evacuation fixtures exercise forwarding without enrolling objects in RC
ownership; both kinds of fixture remain test-owned and unpublished.
The classification-only part of 5c now has `gc::EvacuationSources`: a snapshot
of selected BumpHeap slabs backed by a private page table, with
forwarding-safe generation and NonMoving checks. It distinguishes fresh
destinations from selected sources without
object enumeration or per-allocation bookkeeping. The isolated collector uses
[`CloverHeapAdapter`](../src/gc/clover_heap_adapter.h) for real objects in
both young and full tests. Participating stable slabs supply the sweep marks.
The isolated test heap separately distinguishes collection participation
(`is_selected`) from mode-independent movability (`is_movable`), and existing
NonMoving objects from fresh destinations.
The isolated `TracingCollector` consumes both predicates, marks canonical copies
and existing NonMoving objects in a single work queue, and resolves weak targets
through forwarding or marks. This does not supply runtime immortal policy,
stable sweeping, or ownership transfer.
The bounded routing groundwork is documented in
[collection routing and space lifetime](gc-copying-adapter-readiness.md#collection-routing-and-space-lifetime):
minor collections append into existing old/NonMoving spaces; full moving
collections use a separate ordinary destination while retaining NonMoving
storage. Raw-space tests establish separation and lifetime only, not production
retirement or production heap-role changes.
Test-only real-layout integration now composes the collector with actual
OverflowSlots headers, reference slots, mapping containment, destination copying,
and forwarding. It covers young/full routing, explicit remembered slots, mixed
cycles, external weak roots, and retained graph validity after raw input storage
is released. These fixtures never register objects with RC or activate runtime
collection; see the
[integration test boundary](gc-copying-adapter-readiness.md#real-layout-evacuation-integration-tests).
Production movement depends on verified roots and remembered coverage,
tracing lifetime authority, and runtime space ownership. The marking diagnostic
uses the same frame walker as the VM collector.

## Current Stopping Point and Forward Route

[#134](https://github.com/runehol/clovervm/pull/134) established disjoint,
callee-owned interpreter frames. [#199](https://github.com/runehol/clovervm/pull/199)
linked those initialized frames across native calls and re-entry, unified
publication, and switched RC reclamation to the frame walker. At a committed
poll, the collector visits the published cells directly. Only tests build
[identity snapshots](../tests/thread_roots.h) for inspection. Production
tracing still requires complete root coverage. Movement additionally needs
writable aliases and reloads after repair.

In the tracing build, the safepoint trace uses stable slab scratch bitmaps
and existing layout scanners. A test observer sees the marks and repaired
weak links before retirement. Allocation pressure and explicit requests
both schedule the `Collection` action. A bare poll leaves the budget and
allocation bitmaps intact. The stage 6
checklist records the completed fixtures and remaining checks. The verifier
can exercise existing native roots without changing any native API entry points.

### Subsequent review slices

1. **Keep the stage 6 verifier open.** Preserve the focused
   reachability fixtures for scoped native cells, pending exceptions, VM
   persistent cells and canonical immortal roots. Keep expected live
   targets independent of the visitor and include a known unreachable
   graph. Exercise ordinary and forced committed polls in the tracing
   build. Record coverage gaps exposed by the fixtures.
2. **Complete root and layout audits (stages 4 and 6).** Check native
   liveness, slot coverage and required extents for admitted paths. Use
   stage 7 fixtures to check retirement ordering independently.
3. **Validate full stable tracing (stage 8).** Trace from committed roots,
   finish weak repair and sweep all collectible heaps. Establish tracing
   as the sole lifetime authority. Remove the remaining RC interfaces.
4. **Enable full movement (stages 4 and 9).** Audit handles, borrowed
   addresses and alias reloads for admitted paths. Verify one callback path
   before extending the contract. Exercise repeated evacuation and retirement
   while tracing the entire reachable graph.
5. **Introduce generations (stage 10).** Verify strong and weak remembered
   coverage and owner retirement. Then enable nursery allocation, immediate
   promotion and minor collections.
6. **Expand and simplify (stage 11).** Review compiled execution, broader
   layout and native API admission, and transitional cleanup separately.

Liveness and address stability have different gates. A stage 6 fixture can
expose a missing native root before sweeping is enabled. The stage 8 tracing
build must close that liveness gap for each admitted path before tracing reclaims
the object. Rewriting roots and reloading native aliases become mandatory
when that path is allowed to hold references to movable objects. The
accepted sequence keeps tracing lifetime authority ahead of production
evacuation. An interpreter-only configuration remains a scope decision for
the cutover review.

Use a separate readiness sketch for each slice that changes a VM invariant.
An open item closes after its implementation and required verification.

### 1. Resolve Ordinary Reference Spans

Extract the static, SMI-counted, and auxiliary-counted span interpretation from
`ReclamationContext::reclaim_object()`. The query resolves the span's starting
offset and count. Reclamation consumes that result and retains its current
clear-and-release behavior.

Keep custom deallocation separate: it cannot be used to enumerate references.
An unsupported custom layout must not be represented as an empty ordinary
span. This first slice does not require introducing the entire unified
descriptor table or all future callbacks.

This extracts ordinary span resolution from the current release machinery;
`ReleaseKind` does not become the future scanning classification. A custom
deallocator says how current reclamation handles the layout, not whether it
has references or can support scanning and rewriting.

Implemented by `OrdinaryReferenceSpan` and
`resolve_ordinary_reference_span(object, descriptor)` in
`src/memory/native_layout_descriptor.h`, consumed by reclamation. A supported
empty span has a zero count; `std::nullopt` explicitly means custom handling is
required. The result describes one contiguous in-object span and does not
enumerate external storage or disjoint spans.

Completion: existing reclamation behavior passes unchanged, with focused
coverage of static spans, both dynamic count sources, empty spans, and lazy
`Instance` storage. The query must not read uninitialized capacity.

### 2. Enumerate and Rewrite Strong Slots

Expose actual mutable reference locations using the resolved ordinary spans.
Account explicitly for tagged `Value` cells and raw heap-pointer fields rather
than assuming all C++ storage can safely be accessed as `Value &`.

A collector rewrite changes the address of an existing logical reference. It
preserves the required encoding and performs no incref, decref, mutator write
barrier, allocation, or safepoint. Ordinary mutator assignments retain their
ownership behavior.

Implemented by the borrowed `HeapReferenceSlot` view in
`src/memory/heap_reference_slot.h` and the templated
`visit_ordinary_reference_slots(object, span, visitor)` walker alongside the
span resolver. The walker visits every initialized cell in the supplied span.
`load_pointer()` returns null for immediates and null pointers;
`rewrite_pointer()` requires an existing reference and a non-null replacement
in the same pointer storage class.

Tagged references and raw heap pointers currently share their pointer bits,
including the address bits identifying refcounted or interned storage. The
view uses byte copies to access a cell, including storage inside `Member`
wrappers, without treating every field as a `Value &` or invoking assignment
operators. Slot storage must remain valid throughout the visit. Custom scanners
can reuse the view for individual external or disjoint cells in stage 3.

Tests perform simulated replacements and restore owned references before
ordinary refcount teardown. This stage does not relocate VM objects or connect
the primitives to a production collector.

Completion: tests rewrite references between controlled test objects, preserve
immediates and nulls, leave refcounts and ZCT membership unchanged, and never
visit unused inline storage. No VM objects move yet.

### 3. Cover Custom Layouts and Weak References

Implement this stage in bounded slices:

- **3a: separate managed-reference release from native destruction.** Replace
  the combined custom deallocator with independent `custom_release` and
  `destroy` callbacks. Reclamation releases ordinary or custom references,
  invokes optional native destruction, then retires the allocation. Empty
  owning C++ containers during release so destruction cannot release managed
  references a second time. Direct `Member` fields retain their existing
  explicit-release behavior. No scanners, weak processing, movement, or
  ownership-wrapper conversion are part of this slice. This slice is
  implemented for `CodeObject`, `Shape`, and `JitCodeObject`; direct phase tests
  check that native destruction does not release managed ownership again.
- **3b: enumerate and rewrite strong references**, including external owned
  storage in the three custom layouts. The header-defined
  `visit_strong_reference_slots(object, visitor)` takes a concrete callable
  receiving `HeapReferenceSlot`. Visit ordinary spans and then supplemental
  custom slots. For custom slots, dispatch once on the native layout ID using
  the existing registry and pass the same callable into the typed scanner.
  The descriptor derives custom-scan availability from the registered type.
  Release, destruction, and weak repair retain their existing dispatch.
  The `CodeObject` scanner visits the native constant table and owned
  expanded-call keyword names directly. Its VM array wrappers
  expose their backing handles, whose elements are scanned separately through
  the backing objects. Shape exposes class, all descriptor names (including
  latent descriptors), and owned transition names and successors. JitCodeObject
  exposes only its tagged pool prefix. Leave raw weak-cache references and
  `Shape::previous_shape` for 3c. Visits do not recurse, allocate managed
  objects, safepoint, execute Python, mutate container structure, or alter
  refcounts/ZCT state. No production collector or reclamation changes belong
  to this slice. This slice is implemented; regression tests exercise ordinary
  lazy spans, custom enumeration, repeated aliases, external backing-handle
  rewriting, latent descriptor names, and tagged-only JIT pool rewriting.
- **3c: audit remaining layouts and implement weak processing**, keeping
  the original isolated cache experiment separate from the stage 8 policy.
  Use a non-owning `WeakResolver` returning Resolved/Pending/Dead and an optional descriptor
  `visit_weak_units` callback behind
  `visit_weak_reference_units(object, visitor)`. The initial owner-wide,
  late-only interface has been replaced by per-unit enumeration and callbacks.
  Early repair preserves unresolved references; after strong closure the
  resolver reports an unforwarded source as dead, without marking or
  dereferencing dead inputs. Shape exposes its back-link as one unit.
  CodeObject exposes each IC entry as a unit and repairs all raw cache
  references, respecting shape-key sentinels and active union arms, or resets
  an entire entry if a target dies. Include keyword-call caches in full cache
  clearing. Successful repairs are RC-neutral; resetting an expanded-call
  entry releases its strongly owned keyword-name plan through normal ownership
  rules. Those names have already participated in strong closure. Use fake
  liveness/forwarding maps with physically live objects in tests, restoring
  successful substitutions before RC teardown. Audit each registered layout's
  strong, weak and native-only storage without changing production reclamation
  or adding Python weakref objects. The callbacks and fake-liveness tests are
  implemented. The exhaustive
  [Native Layout Reference Audit](native-layout-reference-audit.md) records
  ownership, weak fields, native-only state, and unresolved relocation
  prerequisites. Old-backing count zeroing is RC-only bookkeeping scheduled
  for post-cutover removal, not a tracing/copying prerequisite.

Audit every native layout, including references in C++ containers, backing
records, compiled code, and caches. Separate strong-slot enumeration, weak
processing, managed-reference release, and native destruction. Existing custom
deallocators are evidence to inspect, not a complete inventory of tracing needs.

The current custom layouts are `CodeObject`, `Shape`, and `JitCodeObject`.
All three must support complete strong-reference scanning and rewriting,
separate weak processing where applicable, managed-reference release while
refcounting remains, and independent native destruction. `JitCodeObject`'s
tagged constant-pool slots are included even though they live outside its own
allocation.

Ordinary strong spans, additional custom scanning, and custom destruction may
coexist in one descriptor. Custom destruction neither implies an empty strong
span nor prevents scanning. These layouts eventually live in non-moving
storage, but their outgoing references to movable objects must still be traced
and rewritten.

Use the unified layout design in
[Native Layout Descriptors](native-layout-descriptors.md) as the target. Migrate
its queries and consumers in bounded slices. Report object extent, copy
extent, and strong slots separately; retain the shape-derived `Instance`
capacity and auxiliary initialized prefix.

The first unification step is implemented: `native_layout_descriptor_for(id)`
returns one static record containing the existing release and object-size parts.
Reclamation, scanning, and size-query consumers use it; the separate tables and
lookup APIs are removed. `NativeLayoutInfo` adds non-optional
`allocated_size` and `copy_size`, plus an optional ordinary strong span with a
64-bit count. Raw backings copy their full byte extent without pointer scanning;
lazy instances copy their initialized prefix. Empty trailing placeholders remain
reserved but are excluded from the copy prefix. Custom scanners stay separate.
This query does not enable movement, and the compact formula migration remains
subsequent work.

Deferred weak repair follows strong closure. The stage 3 cache callbacks
are historical groundwork. Stage 8 makes cache entries strong. Objects in
stable storage still expose outgoing references to movable objects. Resource-owning layouts need a deliberate destruction and
placement contract before they can enter a moving space.

Completion: a per-layout audit identifies every reference category, and tests
exercise custom enumeration and weak repair/clearing without performing a real
collection. No layout is considered fully traceable merely because it has a
release descriptor.

### 4. Publish Mutable Roots

Replace address-only root discovery with enumeration of the storage that owns
each live reference. The VM walker visits writable cells directly. Tests that
only inspect identities can use `collect_thread_roots`.

Split the audit and implementation by source:

- managed frame slots, excluding frame metadata and non-reference words;
- published accumulator and active code, including restoration after collection;
- thread and VM fields, caches, and immortal/stable objects owning references;
- CloverVM native handles and C++ references live across safepoints;
- JIT mainline, transition, side-exit, and compiled-constant state.

Define how native code roots and reloads live references across safepoints.
Interior addresses and borrowed references require explicit lifetime rules.
For the same logical root stored in multiple places, update every place that
execution can subsequently read.

Completion: root visitors can perform controlled rewrite tests, and resumed
execution reads the rewritten locations. No potentially movable reference
survives solely through conservative discovery or a positive refcount.

#### 4a. Scoped Native Root Cells

Introduce `ScopedRoot(ThreadState &, HeapReferenceSlot)` as an allocation-free,
non-copyable, non-movable LIFO registration of one initialized native cell.
`ThreadState::visit_native_root_slots(visitor)` visits the actual
writable cells, including distinct cells aliasing the same object. Registration
borrows storage and performs no retain/release operations. The cell and thread
must outlive registration; the cell must remain writable and address-stable.
Enumeration cannot mutate the chain, allocate managed objects, or reenter.

Callers must reload the registered cell after safepoints rather than retaining
an extracted raw pointer. Use `Root<T>` for stack locals that must survive collection.
The collector visits registered cells
alongside managed frames. Test scope cleanup, aliases, per-thread isolation,
controlled rewrites and liveness across collection.

#### Root Slices

- **4b.1: Thread persistent roots.**
  `ThreadState::visit_persistent_root_slots(visitor)` enumerates the
  native-layout class array, five exact-shape caches, and both initialized
  pending-exception cells. Visit all physical aliases without RC operations.
  The method is non-const because it exposes writable member cells; current
  reclamation takes a mutable thread reference and consumes these cells through
  the same read-only adapter as scoped native roots. Do not treat ZCT entries,
  native pointers, mixed JIT storage, or saved interpreter state as persistent
  roots. Verify coverage, getter-visible rewrites with restored substitutions,
  unchanged ownership, and reclamation visibility.
- **4b.2: VM persistent fields.** Enumerate builtin identities, helper
  functions, modules, shapes, and entry adapters through the non-const
  `VirtualMachine::visit_persistent_root_slots(visitor)`. Include the
  actual `OperatorStep::dunder_name` cells, not native table-storage pointers.
  Visit initialized null/inline cells and every alias without RC operations.
  Feed thread and VM root cells directly to the collector in
  `VirtualMachine::run_tracing_collection()`. Keep intern tables, pointer-keyed maps, and JIT execution internals
  out of this slice. Audit managed VM fields against the visitor for
  completeness. Tests check cache presence/reuse, restored getter-visible
  rewrites, untouched dispatch metadata, and production reclamation liveness.
  Do not reconstruct a complete pointer inventory or assert visitation order,
  counts, backing capacities, or offsets: logical views can share cells, and
  duplicate visits need not affect observable correctness.
- **4b.3: Read-only builtin-class roots.** Add
  `VirtualMachine::for_each_builtin_class(visitor) const`, walking values in
  `builtin_classes_by_name_` without changing entries or keys. Its names and
  classes are immortal and non-moving: return class pointers by value, not
  writable map cells. Full tracing seeds those classes alongside existing
  VM/thread roots, then follows their outgoing cells through
  `visit_strong_reference_slots` with normal visited-object tracking. Reachable
  immortal owners do not move, but their references to movable children can be
  repaired. Do not enumerate all immortal-heap allocations as implicit roots.

  Skip the interned-string table: interned strings have no unique movable
  children, and their non-moving shape/class are accessible from the VM.
  No string/map relocation, rehashing, heap-wide walk, or new lifetime policy.
  Expose the builtin-class root walk and test-only graph traversal; do not add
  a production tracer or change current RC reclamation. Verify canonical roots
  survive public builtin rebinding/deletion, traversal handles cycles and
  reaches child objects, and restored child-cell rewrites leave class/name
  identities and map lookups unchanged. Nursery collections use remembered
  owners; initialization and mutation barriers belong to stage 10.
- **4c: Published interpreter state (implemented).**
  `ThreadState::visit_published_root_slots(visitor)` visits the
  active code and the accumulator saved in `PublishedFrameState` as writable
  cells. The safepoint helper returns the saved accumulator after collection,
  and interpreter dispatch reloads that value. Current reclamation reads
  these cells. Explicit native saves remain roots through `ScopedRoot`.
- **4d: Writable managed frame walker.**
  - **4d.1: Publish the frame position (merged in #199).**
    At a committed poll, the record holds the active FP, tagged code object,
    resume PC, and saved accumulator. An initializer publishes its own FP
    and layout-only code object with an empty resume PC. An idle record starts
    at the sentinel. The code layout supplies the frame extent for an active
    record.
    See [Native/Managed Boundary Contracts](native-managed-boundaries.md#frame-links-across-native-re-entry).
  - **4d.2: Use the initialized frame layout.** `Enter` initializes the
    ordinary below-FP slots and continuation storage before polling. The
    initializer initializes its own slots before publishing. AArch64 recovery
    materializes the interpreter frame before it can poll. The walker visits
    every initialized reference-capable slot, including slots that may hold
    `not_present` after a control-flow join. Earlier selective clearing
    experiments are recorded in the [normal-entry](gc-local-entry-clears-performance.md)
    and [loop-entry](gc-loop-entry-clears-performance.md) performance reports.
  - **4d.3: Enumerate writable cells at a committed safepoint (implemented).**
    The memory-layer `visit_managed_frame_root_slots` takes the thread for
    stack bounds, a known-current scan record, and a synchronous callable
    receiving `HeapReferenceSlot`. The signature and padded parameter count
    locate each frame's parameter cells.
    `n_locals + n_temporaries` gives the ordinary range immediately below FP.
    If the frame has a continuation, its saved value is at the frame's low
    address. Visit each of these cells as a `HeapReferenceSlot`, including
    the handle cells in extension and initializer frames and distinct cells
    that point to the same object. Visit the tagged caller-code header cell
    and follow it with the saved FP, stopping at the sentinel. The layout
    skips raw FP and PC fields, alignment padding, and scalar continuation
    metadata. Keep code objects stationary for this slice.
  - **4d.4: Verify enumeration and rewriting (verified).** Compose the frame visitor
    with the existing published-root visitor so the accumulator saved in
    the record participates in the same root set. At a forced poll, rewrite
    that accumulator cell and verify the next bytecode reads the replacement.
    Exercise native re-entry by visiting the outer frames from the callback
    through its adapter and the initializer. Rewrite a suspended frame slot
    or an initializer handle cell and verify the resumed consumer reads the
    replacement. Cover initialized slots at interpreter entry and AArch64
    re-entry after recovery. Production reclamation kept its contiguous scan
    throughout this slice.
  - **4d.5: Unify frame publication and use it for reclamation (verified).**
    Native transitions and committed safepoints update the same
    `PublishedFrameState`. On return to native, the adapter or initializer
    republishes the enclosing FP and code from its frame link. Refcount
    reclamation starts the frame walker from each thread's publication and
    composes frame slots with published, registered native, and thread and
    VM persistent roots. Before the switch, both scans agreed on protection
    decisions for all zero-count candidates checked by the regular Debug
    suite across the ZCT and allocation-epoch bitmap paths.
    The regular Debug suite and Release opcode-frame check passed after the
    switch. #199 reports agreement on 8,285,352 zero-count protection
    decisions across 133,977 collections. This comparison establishes RC
    protection for those candidates. Movement also requires authority and
    reload for every surviving alias. With stationary code, the initialized
    interpreter layout can serve a restricted collector if every visited cell
    remains valid and repairable. Dead values may stay live until overwrite or
    frame return. Measure retention before requiring per-PC liveness.
- **4e: Native roots and relocation.** During stage 6, check reachability
  through the published native frames, handle chains and scoped cells. An
  explicit `Root<T>` retains its target under RC and publishes a writable
  cell under tracing. Native callers reload through the root after re-entry.
  Record other native alias gaps for the movement review.
   PR #200 closed three scoped callback paths:
   - **Operator fallback.** After the walk, dispatch reloads operands from
     frame registers, the rooted accumulator, or the retry slot. An
     `x += y` regression rewrites both operands during descriptor re-entry
     inside the retry and verifies that the reflected method uses them.
     The regular Debug and Release opcode-frame checks passed.
   - **Native module registration.** The builder reloads the module from
     the initializer frame's parameter slot at each registration. A scoped
     root protects the importer's owning cell through its last use. The
     focused re-entry test rewrites both cells and checks value and function
     registration, ownership release, and the post-init `sys.modules` lookup.
   - **Native dictionary set and contains.** The two C API entry points
     keep the exact-string fast path and use the builtin managed methods
     for other cases. Their frame slots keep the receiver and operands
     writable across `__hash__` and `__eq__`. The focused C API regression
     rewrites those slots and checks that set and contains use the replacements.
   - **Native relocation contract for admitted paths.** Revisit this
    during stage 9 readiness. A `clover_handle` is an interior cell
    address. Overflow `HandleChunk` storage must remain stationary while
    C handles and context cursors point into it, and its values and chain
    links remain traceable. Native consumers must reload relocated
    references from authoritative cells. For a native probe, review the
    receiver, key and candidate cells, reacquisition of backing storage
    after re-entry, and existing mutation checks. Choose the implementation
    boundary before converting further C entry points.

  For each relocation slice, rewrite the authoritative cells in a
  controlled re-entry test and verify that the resumed consumer reads the
  replacement. Account for any owning cell the test rewrites.
- **4f: JIT boundaries and closure audit.** Bounded AArch64 entry and recovery
  to a materialized interpreter frame are implemented. Tagged constant-pool
  visitation is implemented. Compiled safepoints still need maps of physical
  roots, writable register-save locations, and verification that resumed
  code reloads aliases. Audit compiled constants and embedded stable metadata
  lifetimes separately. [PR #128](https://github.com/runehol/clovervm/pull/128)
  proposes root maps and writable unwinding as documentation. Keep exit
  reconstruction separate and preserve transition execution's no-safepoint
  contract. Loop-backedge safepoints remain outside this slice.

A proposed interpreter-only startup mode would exclude compiled activations
throughout collection-capable execution. `CLOVERVM_ENABLE_JIT=OFF` defaults
ordinary tiering off. AArch64 dispatch can still enter a published code object,
so verify the mode at compiled publication and entry boundaries, including
explicit publication and standalone entry.

### 5. Header and Remembered-Set Groundwork

Add generation and remembered state without removing refcount, lifecycle, or
native-layout state. Keep the total header eight bytes: state byte, 8-bit native
ID, 16-bit aux count, and 32-bit RC. The implemented state encoding uses bits
0--1 for generation, bit 2 for per-object NonMoving, bits 3--4 as the pointer-tag
forwarding discriminator (zero normally), bit 5 spare, and bits 6--7 for normal
RC lifecycle. Preserve normal fields through accessor-based updates. The accepted
eight-byte transition and final eight-byte
target are specified in [GC Object Header](gc-object-header.md). Implement the
transition's byte-state/encoded-pointer representation without enabling production
forwarding, since a forwarding store destroys RC too. Migrate to the wider
final native-ID/aux fields only in an explicit later layout cutover. Generation
is retained in the source forwarding word. Audit moved RC/native-ID/aux offsets and
measure performance even though total header size is unchanged.

The representation is implemented with standalone `HeapHeader` storage contained
by `HeapObject`. Pointer-tag detection, target decoding (`~0x03`), one-way
NonMoving accessors/delegates, and encoding tests are implemented. The allocation
path sets NonMoving before publication for immortal objects and layouts
declaring `native_destroy`. Ordinary managed layouts remain movable.
Shared construction accepts no placement policy. The tracked heap publishes
the valid-object bit after header initialization. Stack construction and
raw collector copies are outside that path.
Keep every accessor fully inline and header forwarding
reads/writes within HeapHeader. Do not add per-layout relocation constructors.

NonMoving is independent of generation and can change from clear to set only
through a one-way stable-placement transition. A movable string/backing may be
copied into stable storage before a raw address is exposed; the source remains
a movable forwarding source. Do not pin a nursery source in place by merely
setting its bit. Full pinning bits/counts are deferred until reference mapping
is in place. These header slices do not enable promotion, production forwarding,
nursery routing, or barriers. The detailed slices and verification are in
[the header contract](gc-object-header.md#code-migration-slices).

The standalone remembered-set primitive is implemented with reusable
4 KiB linked blocks and header-based deduplication. Its post-store recording and
minor-reset contract are exercised on test-owned headers and through real-layout
evacuation, including conservative overwritten records and repeated collections.
The accepted [generational weak collector](../proofs/gc/young-weak.md) uses
one remembered-owner set for strong and weak edges. Record the old owner on
either kind of store to a young target. Minor collection scans that owner's
strong slots and visits its exact weak repair units. It then drains strong
closure and finishes deferred weak repair before resetting the set. Weak-only
edges require recording, but they confer no liveness.

Runtime stores and thread buffers are deferred to stage 10.
The standalone `adopt_from(RememberedSet &&)` handoff splices active
blocks in constant time, preserving entry addresses and header membership.
Sealed counts allow partial intermediate blocks. The receiver keeps its active
prefix and takes the entire source chain; the source becomes empty and receives
the receiver's displaced spare cache. Boundary/cache-exchange/destruction tests, resealing
after refill, and repeated real-layout minor collections exercise the transfer.
This establishes the isolated data structure and test protocol. The first
production tracer scans all reachable owners on each collection.

### 6. Exercise Tracing Without Reclaiming Through It

Run the verifier at a committed safepoint in the tracing build. The VM
completes the poll synchronously for a single mutator. Concurrent mutators
require a separate quiescence and publication review.

Compare independently identified live and unreachable objects for each
root source. Inspect marks before ending slab participation. An unreachable
cycle should remain allocated and unmarked. Repeat the poll after removing
a root to check that the new trace starts with fresh marks.

Broaden the verifier through root and layout audits, reachable-slot and
extent checks where required. Schedule native reload and handle-placement
changes with movement readiness.
The verifier may expose native liveness gaps that must close earlier for
a supported tracing-authoritative configuration.

Completion: normal execution and forced-safepoint tests exercise this verifier
without changing addresses or lifetime authority. Scanning completeness still
requires the explicit layout/root audits; a successful traversal alone cannot
prove it.

### 7. Implement Evacuation Against a Test Heap

Implement forwarding, growable slab-backed destinations, initialized-state
copying, root repair, one destination-independent work queue, and weak processing
through the agreed collector interface. Preserve readable layout
metadata when a source object or its shape has already been forwarded.

Test cycles, shared children, duplicate roots, old-to-young references, and work
whose edges alternate between ordinary and stable destinations. Each object is
copied, forwarded, and enqueued independently. Overflow backing
storage is discovered through an ordinary strong slot; owner/backing adjacency
is a deferred optimization, not part of the collector interface. No bitmap
walk or Cheney/slab scan cursor is required. Collector-only allocation during
enumeration must preserve visited storage and must not reenter the mutator/GC.
Destination and work-queue allocation failure are fatal; there is no rollback,
recoverable allocation result, or resumption of a partially rewritten heap.
Moving storage uses plain bump allocation. Tracked and stable slabs retain
their role-specific bitmaps.

Implement in bounded slices: test-heap single-object copy/forwarding primitives,
shared copying traversal, isolated weak units/source disposal, then CloverVM
weak-unit enumeration. The [weak repair unit design](gc-weak-repair-units.md)
defines early resolution, exact-unit deferral, and coordinated entry/payload
invalidation. The [generational weak collector](../proofs/gc/young-weak.md)
exercises owner-based weak coverage in the isolated collector and the model.
Production store wiring belongs to stage 10. See the
[adapter design](gc-collector-heap-adapter.md#evacuation-implementation-stages).
Production copying-adapter readiness follows separately; these slices do not
change production object-header layouts, frame roots, barriers, or lifetime
authority.

The [single-slab fixture](../tests/test_gc_real_layout_evacuation.cpp#L354)
establishes the order of weak repair and slot reuse. The allocator can now
enumerate dead slots before publishing the completed free bitmap. The
[multi-slab fixture](../tests/test_gc_real_layout_evacuation.cpp#L445)
exercises the following steps. The first three changed the shared
allocator and the former RC path. Stage 8 also uses stable marking and sweep
for explicit and allocation-triggered VM collections.

1. **Align slab mappings.** Use `DefaultSlabSize` (64 KiB) as the power-of-two
   base alignment, independent of mapping length. Use the alignment mask
   with `mach_vm_map` on macOS. On Linux, overmap and trim whole pages at
   both ends. On Windows, use the system reservation granularity when it
   suffices or request alignment with `VirtualAlloc2`. Preserve logical
   allocation bounds. Verify alignment, last-byte access and release for
   ordinary and irregular oversized lengths.
2. **Store the slab backpointer.** Reserve the first pointer-sized word of
   the mapping for the owning `SlabAllocator *`. The existing 8- and 16-byte
   tag offsets leave room. Mask off the low address bits of a known
   slab-backed object start and load the pointer. Every ordinary object
   starts in the first 64 KiB. A dedicated oversized mapping has just one
   object at the initial offset. This lookup cannot validate arbitrary
   addresses or interior pointers. Test both offsets, the last ordinary
   slot, oversized objects and reuse across slab roles.
3. **Remove the live slab registry.** Use the backpointer in
   `ReclamationContext::finish_reclaim_object()` while the tracked object
   still occupies its slot. Preserve bitmap clearing, pins and deferred
   slab release. Remove `SlabAddressRegistry`, registration on allocation
   and return, and the VM and heap plumbing. Verify reclamation on older
   and dedicated slabs. Tests that check released addresses must observe
   pool state without reading retired mappings. Keep the separate
   `EvacuationSources` index for moving-source selection.
4. **Select stable slabs at collection start.** `StableSpaces` retains
   the participating heap pointers and visits each existing slab once.
   `stable_begin_collection()` initializes the slab's inline scratch bitmap
   with every valid slot free and sets its participation flag. The installed
   bitmap still governs allocation. Marking can follow the backpointer
   and reach the scratch word directly. On destruction, `StableSpaces`
   revisits the heaps and ends any remaining participation. Ending a
   collection clears only the flag. Scratch bits are invalid until the next
   preparation.
5. **Mark and sweep.** Clear the scratch free bit for each live selected
   slot. A copy into an existing hole consumes the installed free bit too.
   Slabs acquired during evacuation do not participate. Their installed
   bits already describe all new allocations. Enqueue and scan every fresh
   copy exactly once, including copies in these new slabs. After strong
   closure and weak repair, walk the participating heaps again. Retire dead
   slots before publishing completed bitmaps or returning empty slabs.
   Preserve occupancy on new slabs. End participation before deinitializing
   or returning a slab to the pool. Assert that no pooled slab participates.
   Collect again with roots removed to verify that the new slabs now
   participate normally.

Completion: the isolated algorithm preserves the test heap's reachable graph,
and the Lean model and executable comparisons described below cover its state
transitions. Completion also requires stable fixtures to verify retirement
and reuse independently of the abstract model.

### 8. Transfer Lifetime Authority to Tracing

**8j.1. Single collector.** The temporary build switch allowed side-by-side
verification during bring-up. All targets now use stable tracing.

**Allocation.** Route ordinary collectible objects to stable size classes
or dedicated oversized mappings. Keep immortals on the VM's bump heap.
Apply the strong cache contract from the first cache fill so tracing never
inherits potentially dangling RC cache fields. Define how allocation pressure
requests a committed safepoint and how the collector finds every participating
heap, including storage left by exiting threads.

**8g. Allocation pressure.** The tracing build uses a [fixed VM budget](generational-copying-gc.md#stable-heap-allocation-pressure)
of 4 MiB. Charge capacity on slab acquisition. At the next committed poll
after exhaustion, collect and reset the budget. A bare poll preserves the
remaining budget. Tests can force the first collection and re-arm the
collection action after each poll independently of allocation pressure.
Observer tests can explicitly request a poll without collection through
`request_poll_for_testing()`.

**8g.2 verification.** The tracing Debug check passed with 2,621 tests
and 38 skips. All 136 focused RC tests passed. Eight expensive forced
replays run under `check-all`. Seven completed in tracing during bring-up.
The slice-ordering replay was stopped after 41 minutes without a verdict.

**Later tuning.** Compare the fixed budget with the MemBalancer square-root
rule from [Optimal Heap Limits for Reducing Browser Memory Use](https://arxiv.org/abs/2204.10455).
Measure collection duration and allocation throughput, including workloads
that reuse many slots. Compare peak memory and total GC time on the same
workloads. Adaptive tuning can wait until after stage 8.

Every collection is a stop-the-world full collection. No generation selection,
forwarding, remembered-owner buffers or generational write barriers are needed.

1. **Mark.** Prepare all collectible slabs, including full and oversized
   slabs. Seed
   the complete root set, including canonical builtin classes. Follow strong
   edges through reachable immortal owners without sweeping their storage.
   Scan active `CodeObject` cache references strongly under the
   [tracing cache contract](generational-copying-gc.md#inline-cache-references).
   Preserve lookup validity checks.
2. **Repair.** Visit weak units on reachable owners. Finish deferred repair
   after strong closure. Clear dead shape predecessors before destroying
   targets. Full traversal finds these units without a store log.
3. **Retire and publish.** Destroy dead constructed objects across all
   participating heaps before publishing any completed bitmap or returning
   empty slabs. Keep native destruction separate from managed-edge release.
   Ensure no deferred RC work can later act on recycled addresses.

**Verification.** Run the shared and tracing suites in the default Debug build.
Exercise root-only objects, unreachable cycles, cache replacement, weak-only targets, native teardown, repeated reuse
and shutdown. Require native liveness for each supported path even though
addresses stay stable. Test normal allocation pressure and forced polls with
no remembered records or ZCT processing.

**8j.2. Deferred reclamation removal.** Ordinary overwrites and deletions
use the same inline storage write. New properties still initialize the
instance slot prefix. Tests that need reclamation request a collection and
enter a committed safepoint. Thread exit leaves the stable heap with the VM.

**8j.4. Wrapper cleanup.** The [member wrappers](typed-handles-and-expected.md#ownership)
store values and pointers directly. Only explicit root registration or
traversal from a live owner makes these references visible to tracing.

**Before movement.** Verify that no queued address or RC
cleanup can act on evacuated storage. Forwarding overwrites RC and lifecycle
fields. Later header repacking is independent of this gate.

### 9. Enable Full Moving Collection

**First moving policy.** Keep the stage 8 stop-the-world full traversal.
Restrict which layouts can move and which execution paths can run. Every
collection covers every moving heap and every collectible stable heap.
There is no nursery, age-based promotion, remembered set or generational
write barrier. Every reachable owner is scanned on each collection.

**Admission.** Require complete slots, verified copy extents and object lifetime,
forwarding-safe metadata, and an audit of identity, hash and raw-address use.
Keep code and other objects with unresolved address dependencies stable.
The existing Float NaN hash is location-independent. Keep the separate
`id()` and pointer-keyed identity policies explicit. Check `is` and existing-key
lookup across repeated movement. A raw export must keep the exposed allocation
alive and address-stable and prevent invalidating resize for the export lifetime.
The Clover UTF-8 copy-out API needs no such borrow.

Before admitting native execution that can hold movable references, close
the relocation and reload gates in stage 4e. Keep handle cells and retained
raw exports address-stable. Verify that native continuations consume rewritten
roots across re-entry. Guard unsupported engines. Compiled movement has its
own publication and recovery gate.

**JIT compiler roots.** Determine whether collection can run during compilation.
This question applies even to non-moving tracing. If compilation excludes
safepoints, document and verify that invariant through publication. Revisit
it before introducing a compiler safepoint.

The [compilation session](../src/jit/compilation_session.h) assumed general
pinning. Keeping a copy in `retained_values_` neither registers a root nor
updates copies held elsewhere. If compilation can safepoint, inventory all
live managed references in compiler state, including IR constants, temporary
values and pending constant pools. Expose writable roots and reload aliases
after collection. Replace the pinning helper accordingly. Force collection
mid-compilation and verify that the resulting code uses the surviving,
rewritten references. Audit compiled execution separately.

**Collection and retirement.**

1. Route admitted allocations to moving bump storage. At a committed poll,
   freeze all moving inputs, invalidate borrowed allocation cursors and
   prepare all stable heaps for sweep. The memory manager owns the fresh
   moving destination and the stable destination.
2. Seed the same roots as stage 8. Copy each live moving object once, install
   forwarding and rewrite incoming slots. Scan copies, marked stable objects
   and reachable immortals to closure, including references back into moving
   storage. A movable survivor can move again at the next full collection.
3. Finish weak repair while source mappings are valid. Verify that surviving
   roots, strong slots and weak units contain no source references. Complete
   native teardown of dead objects without destroying transferred resources
   on forwarded sources. Publish reusable stable slots, retire source mappings
   and install fresh mutator cursors before resuming execution.

Force successive full collections with source poisoning or release and address
reuse. Check sharing, cycles, weak-only targets, identity, native re-entry and
shutdown. Verify pressure and poll behavior, pauses and retention. After
forwarding begins, failed collector allocation is fatal under the accepted
protocol.

### 10. Introduce Generational Collection

Keep the stage 9 full collector as the reference for checking partial
collections. Introduce young and old allocation roles for movable objects.
Decide the old generation's full-collection movement policy separately.

**Generational prerequisites.** A minor collection skips most old objects.
Before enabling it, establish how the collector finds every incoming edge
from outside the nursery.

- Wire owner recording for strong and weak stores into old, stable and
  immortal owners. Cover construction, ordinary members, raw pointers,
  backings, bulk copies, class and shape updates, handles, cache writes and
  admitted generated stores. Cache references are strong. A store to
  `Shape::previous_shape` records its owner without retaining the target.
- Define thread publication and handoff. Compare remembered coverage with
  an exhaustive scan of both edge kinds using test generations before
  enabling nursery allocation. Exercise overwritten stores, weak-only
  targets and surviving aliases across successive minors. Measure hot paths.
- A full collection in this mode can destroy or forward a recorded owner.
  Discard obsolete entries and reset surviving membership safely before
  storage reuse. Never run the minor reset on invalid or forwarded owners.
  Verify recording after reuse. See [gaps 5 and 6](gc-stable-heap-and-weak-repair-gaps.md#5-cover-weak-stores-during-minor-collection).

**Minor collections.** Once remembered coverage is verified, route new
movable allocations to the nursery. Freeze nursery inputs and retire their
allocation cursors. Trace from roots and remembered owners. Promote every
survivor immediately to old or stable storage and scan its outgoing edges.
Finish weak repair before reclaiming the nursery. Skip stable sweep on minors.

Exercise successive minors interleaved with full collections. Compare
reachable values, identity, sharing and repaired slots with equivalent full
collection runs. Account for retention by unswept owners when comparing weak
targets. Verify nursery pressure, pauses and retention before enablement.

### 11. Expand Coverage and Retire Transitional Machinery

Expand nursery admission by audited layout family. Remove obsolete lifecycle
fields and repack the header in a later slice. Stage 8 already requires retirement
of RC ownership and ZCT processing before movement.

Purge RC-specific array-backing retirement once tracing is authoritative and no
supported RC reclamation path needs it. In particular, remove the
`set_value_cell_count(0)` writes to old backings in `ValueArray::reserve()` and
`HeapPtrArray::reserve()`. The front array exclusively owns its backing: growth
copies live elements into a new backing and replaces that reference; the old
backing then becomes unreachable garbage. Do not clear its stale references or
normalize its element count for tracing, which does not scan unreachable
backings. Retain the current zeroing while RC remains active to prevent double
release. This cleanup does not remove layout/count metadata needed to
scan or copy the live backing safely.

Capacity shrinking, more precise remembered entries, barrier specialization,
and further allocation optimizations follow measured needs. The documented
`Instance` shrinking policy preserves existing inline locations; it remains a
separate evacuation optimization.

## Lean Model and Proof Obligations

The first slice is implemented in [proofs/gc](../proofs/gc/README.md), a separate
Lean 4.35.0 project using only bundled libraries. It models finite-graph strong
closure after reference-slot decoding, with an executable FIFO collector and an
independent reachability specification. Checked proofs establish exact marked
reachability, exactly-once scanning of reachable objects, no scanning of
unreachable objects, and an empty queue within at most `n` scans for `n` objects.
The default build checks examples and guards the public theorems' axiom
dependencies. This first slice has no moving/weak/barrier theorem or C++
refinement claim.

The second slice, [copying discovery and forwarding](../proofs/gc/copying-discovery.md),
is implemented separately from marking. It proves local canonical-reference
uniqueness, no source merging, faithful initial strong-field copying, preserved
forwarding/records, NonMoving behavior, marked outputs and stable rediscovery.
All source objects participate. In isolation, this discovery slice does not
prove copied-field scanning, complete evacuation, minor filtering, weak repair
or source disposal. There is no production integration or C++ refinement claim.

The final [strong-evacuation slice](../proofs/gc/strong-evacuation.md) implements
live-field scanning and repair, including NonMoving originals and destinations.
Its checked simulation of the mark algorithm proves graph/root preservation,
exactly-once reachable scanning, closure within `n` scans and abstract disposal
safety for movable sources. It refines copy-field invariants to permit canonical
rewrites without changing origin/placement. Minor filtering/barriers, weak repair
and C++ refinement remain separate obligations; runtime collection is not enabled.

The [weak-repair slice](../proofs/gc/weak-repair.md) extends the full-selection
collector with stable unit IDs, external and per-owner enumeration, early repair
and exact deferred late visits. It proves non-retention, stable early resolution,
unique visits, late completion, all-live payload preservation, coordinated reset
when any target dies, and retained weak-reference disposal safety. The concrete
callback has two nullable guards and a tagged weak payload, with all three
references weak. Arbitrary callback policy, RC/native cleanup and storage-lifetime
enforcement are not proved.

The [generational strong slice](../proofs/gc/young-strong.md) adds full/young
selection over proof-carrying heaps, complete strong remembered-owner coverage,
actual old-field repair, selected reachability and disposal safety. The host
CPython comparator and bounded Hypothesis campaigns exercise full and strong-only
young collection against the C++ file runner.

The [generational weak slice](../proofs/gc/young-weak.md) extends the young
driver, proofs and both runners to one remembered-owner set covering strong
and weak fields. It proves scheduling, repair completion and abstract
retained-reference safety given complete coverage and stable repair-unit
storage. The campaigns also generate mixed strong and weak heaps. Runtime
barriers, physical retirement, native teardown and C++ correspondence remain
outside those guarantees.

The remaining direction is:

Model a finite heap graph with roots, strong and weak slots, generation/space
classification, forwarding, and pending scan work. Represent logical object
identity separately from physical addresses. State adapter assumptions
explicitly: complete roots and slots, valid layouts, stable source metadata,
exclusive collection access, and successful resource acquisition for the
successful-collection theorem. Allocation failure is a separate terminal outcome,
not a resumable partially evacuated state or a whole-heap preallocation promise.

The implemented strong model covers unique destinations, graph preservation,
strong source-disposal safety, termination and closure across ordinary and
NonMoving destinations. Remaining extensions are:

- prove the write barrier preserves coverage of strong and weak old-to-young
  references across stores and repeated collections;
- extend the implemented representative weak-unit protocol to any additional
  callback/ownership contracts required by runtime integration;
- extend executable campaigns to further supported phases and failure-preserving
  shrinking, without claiming formal C++ refinement from differential agreement.

Build the model alongside the isolated collector rather than reconstructing it
after runtime integration. Compare executable model results with the C++ test
heap over generated small graphs and mutation sequences. State which C++
operations correspond to each model transition. A proof of the abstract model
is not a proof of the handwritten C++ implementation; layout tests, root tests,
runtime verifiers, and executable comparison address that remaining boundary.

## Implementation Discipline

Each slice starts from a concrete readiness sketch and finishes with a usable
runtime state. Preserve the existing collector until its replacement contract
has a tested consumer. Check C++ changes with the required debug build and
tests, and follow the repository's release-check rule for pushes to `main`.
Documentation and Lean-only changes use their relevant content or proof checks
instead of unrelated VM rebuilds.

Stage 1's ordinary reference-span resolution is implemented and consumed by
existing reclamation. Remaining native-rooting, runtime integration, and
lifetime-cutover decisions receive their own bounded reviews. The staged
direction does not silently settle those material implementation decisions.
