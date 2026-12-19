# Generational Copying GC Design Notes

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Partial |
| Scope | Generational moving collection, root and slot rewriting, stable placement and exports, and CloverVM native handles |
| Owning layers | The memory manager owns collection; object layouts, root publication, and native APIs provide trace/update boundaries |
| Validated against | Stage 10b.1 accounting based on `14ad7d8a` (2026-12-19) |
| Supersedes | Earlier non-moving generational mark-sweep direction |

CloverVM introduces movement before generations. The
[implementation plan](generational-copying-gc-implementation-plan.md)
separates the two changes so full traversal can verify relocation before
minor collections start relying on store barriers.

| Stage | Collection scope | How incoming references are found |
|---|---|---|
| 8. Stable tracing | Mark and sweep all collectible stable heaps | Trace the entire reachable graph from roots |
| 9. Full movement | Evacuate every moving heap and sweep all collectible stable heaps | Trace the same graph and rewrite every surviving reference to a moved object |
| 10. Generations | Add nursery-only collections with immediate promotion | Scan roots and remembered owners on minors, retain full traversal for full collections |
| 11. Expansion | Admit more layouts and execution paths | Verify each new source of references and remove transitional machinery |

Tracing governs object lifetime in every build. Full VM collections evacuate
all young heaps and the current old heap into a fresh old heap and sweep stable
heaps. Collectible allocations for 50 of the 54 registered layouts start on the
young heap. `CodeObject`, `jit::JitCodeObject`, and `Shape` stay stable for native
destruction. `HandleChunk` stays stable because native handles point into its
slots. Immortal allocation is separate.

With `CLOVERVM_ENABLE_GENERATIONAL_GC`, nursery pressure and explicit
minor requests can evacuate just the nursery at a committed safepoint.
Stable pressure and explicit full requests require a full collection.
The [Python intrinsic](../src/runtime/gc_module.cpp) requests a minor for
`gc.collect(0)` and a full collection for positive generations, including
the default. Negative generations post no request. The intrinsic polls before
returning zero to Python. Ordinary builds run only full collections. See the
[scheduling plan](generational-copying-gc-implementation-plan.md#selection-and-completion).

The concrete template/heap-adapter design is kept separately in
[Isolated Collector and Heap Adapter](gc-collector-heap-adapter.md).

This design supersedes the earlier non-moving generational mark-sweep direction.
The VM uses writable roots, layout-based slot enumeration, byte copying, and
strong and weak reference repair. Callback-free [Python weak references](../src/builtin_types/weak_reference.h)
exercise weak repair in production. Young-only collection is exercised in
[isolated fixtures](../tests/test_gc_real_layout_evacuation.cpp) and
[VM tests](../tests/test_gc_minor_collection.cpp).

The target design allows ordinary VM objects to move, so it is incompatible with a collector
strategy that preserves raw addresses for all managed objects. Raw-address
exposure beyond a relocation-exclusion scope instead requires permanent
placement in the non-moving heap.

The target collector uses stop-the-world generational copying.

- Mutators allocate movable objects in per-thread young heaps.
- The collector copies movable survivors into one VM-wide old heap.
- Full collections evacuate the old heap along with every young heap.
- A separate permanently non-moving heap holds extension-owned objects and
  objects or backing storage whose raw addresses must be exposed.
- Roots and heap references are updated after object movement.

Native API support follows from that collector choice:

- VM-internal intrinsic functions may use raw `Value` directly, but cannot let
  unrooted values survive safepoints;
- native code that uses CloverVM's own C extension API sees opaque
  `clover_handle` values that can survive collections through VM-managed
  indirection, but do not guarantee stable handle identity;
- CloverVM C API operations that expose raw object or backing-storage addresses
  ensure stable placement and export/lifetime protection, or use the restricted
  scoped string-access option described below;
- non-moving objects still participate in tracing and remembered-set policy.

The proposed CPython Limited API wrapper system is specified separately in
[CPython Limited API Stable Wrappers](cpython-limited-api-stable-wrappers.md).
It is a prospective client of the collector's stable-storage and trace/update
contracts, not part of the collector itself.

The sections below separate the collector's movement/tracing rules from native
root publication, stable buffer exports, and unresolved identity choices.
Stable export shadows are the preferred buffer direction; whole-object stable
relocation remains a separate option with unresolved old-generation repair.

## Collector Model

Collections stop mutators and native extension execution at safepoints.
Every full collection follows strong references from all roots through
reachable stable and immortal owners. Immortal storage survives regardless
of reachability. Finish weak repair and native teardown before storage reuse.

## Heap Spaces and Movement Policy

### Heap ownership and allocation

The VM owns the heaps and their shared slab pool. Each thread borrows a
young heap for new movable objects and a stable heap for allocations that
require a fixed address. The collector alone allocates into the old heap.
A survivor can outlive its allocating thread, so its destination is
independent of which thread allocated it.

```text
VirtualMachine
├── young_heaps     BumpHeap per thread    ← movable allocations
├── stable_heaps    StableHeap per thread  ← stable allocations
├── old_heap        one shared BumpHeap    ← collector copies only
└── immortal heap   one shared BumpHeap    ← canonical interned objects
```

Under the proposed [bootstrap policy](generational-write-barriers.md#vm-bootstrap),
the VM allocates through the ordinary heaps and runs a full collection at
the end of initialization. Only [intern stores](generational-write-barriers.md#immortal-allocation)
allocate in immortal storage.

Thread exit removes the thread's roots. The VM keeps its heaps in the
collection inventory so references from other threads and VM roots still
reach their objects. A full collection temporarily holds two old heaps.
The current one is a frozen source while the collector fills its replacement.

| Collection | Frozen moving sources | Destination for movable survivors | Stable heaps |
|---|---|---|---|
| Stage 9 full | All young heaps and the current old heap | Fresh old heap | Mark and sweep |
| Stage 10 minor | All young heaps | Append to the current old heap | Skip sweep |
| Stage 10 full | All young heaps and the current old heap | Fresh old heap | Mark and sweep |

### Full movement before generations

[Stage 9](generational-copying-gc-implementation-plan.md#9-enable-full-moving-collection)
introduced young and old allocation roles with full collections only.

1. At the committed safepoint, freeze every young heap and the current old
   heap. Build the source index from their slabs. Keep the fresh old heap
   outside the index.
2. Trace from roots. Copy each live movable object once, install forwarding
   and rewrite references. Scan copies, marked stable objects and reachable
   immortal owners to closure. Objects that require permanent stable placement
   go to stable storage.
3. Finish weak repair and native retirement while the sources are intact.
   Drop the source index before returning any indexed slab to the pool.
4. Replace the VM's old heap with the completed destination. Reset the young
   heaps in place so each live thread resumes with the same heap pointer and
   a fresh allocation cursor. No thread takes ownership of the survivor heap.

A survivor can move again on the next full collection. The full walk sees
every reachable owner, so this stage needs no generational store barriers
or remembered records.

### Generational policy

Stage 10 adds minor collections to the same heap arrangement. The young
heaps together form the nursery. A minor collection traces from roots and
[remembered owners](#generational-barriers-and-minor-collection),
promotes survivors immediately and resets the young heaps. The old heap
keeps its existing slabs and receives the new copies. Full collections
continue to use a fresh destination.

The stable heap is separate from the ordinary old generation. Objects may be
allocated there directly or promoted there before raw-address exposure. Stable
placement is represented by a per-object NonMoving header bit, independent of
generation and native layout. Layout/storage policy determines its initial
value; a normally movable object may later become permanently non-moving.
Promotion to NonMoving is one-way. Full pinning support, including any pin
bits/counts, is deferred until reference mapping is in place.

Stable placement is permanent for the allocation, including after its last export is
released; stable objects remain collectible and participate in tracing and
remembered-set policy.

Full collections reclaim dead stable objects by sweeping slots.
A minor collection skips stable sweep and relies on remembered owners for
references into the nursery. Native handles remain updateable. Raw addresses
exposed beyond a relocation-exclusion scope require stable storage.

### Stable sweep

The isolated implementation separates moving source selection from stable
sweep participation. [EvacuationSources](../src/gc/evacuation_sources.cpp)
indexes the selected moving mappings. [StableSpaces](../src/gc/stable_spaces.h)
prepares the existing slabs of each selected stable heap. The NonMoving bit
alone cannot select a slab for sweeping because immortals also carry it.

| Destination of a stable copy during full evacuation | Allocation | First visit | This sweep |
|---|---|---|---|
| Hole in a participating slab | Clear the installed free bit | Clear the scratch free bit and enqueue | Publish scratch bits after retirement |
| Slab acquired during evacuation | Clear the installed free bit | Enqueue on first copy | Preserve installed bits and cursor |

Both paths scan outgoing edges once. No slab acquisition callback is needed.
An immortal owner also needs its outgoing edges traced and repaired, even
though its storage is never swept. The [isolated fixture](../tests/test_gc_real_layout_evacuation.cpp#L549)
follows a strong root through an immortal cycle. Full evacuation records
visited immortal owners in a collection-local set. Young evacuation scans
only the explicitly supplied remembered owners outside its selection.

Finish deferred weak repair after strong closure. Retire every allocated,
unmarked stable object across all participating heaps before publishing any
free slots. See the [heap design](gc-heap.md#stable-heap) for the bitmap
protocol. The first tracing build uses this sweep without copying.

### Allocation pressure

Full-only builds share one [4 MiB budget](../src/memory/allocation_pressure.h)
across young and stable heaps. In generational builds, Stage 10c assigns
each space its own VM-wide budget with the same pressure action.
Charge the capacity of each slab acquired
for mutator use, including cached slabs and dedicated mappings. Allocations
within a slab and acquisitions by the old and immortal heaps cost no budget.

Each charge uses a relaxed atomic add on the VM's 64-bit byte count.
Only the charge that crosses the budget posts `AllocationPressure` for the next
committed safepoint. Safepoint requests handle publication separately.
Reset serviced counters and change budgets only while mutators are quiescent.
A zero budget disables pressure requests.

The [Stage 10 scheduling plan](generational-copying-gc-implementation-plan.md#10a-centralize-collection-requests)
keeps slab charging in the allocators. The VM-owned [policy](../src/gc/collection_policy.cpp)
selects a full collection for shared or stable pressure and explicit full
requests. Nursery pressure normally selects a minor. Only pressure can
trigger escalation at the minor limit. An explicit minor alone stays minor. The
[VM](../src/runtime/virtual_machine.cpp) consumes the pending actions before
collection and rebuilds empty nursery cursors without charging the budget.

### Stage 10b.1 accounting contract

**Collect statistics on every collection in every build.** The
[statistics](../src/gc/collection_statistics.h) require no build flag,
runtime switch or verifier.
Disabling pressure with a zero budget still leaves measurements active.
Keep slab acquisitions as the scheduling signal. Measure the space that
objects occupy independently so that reuse and fragmentation are visible.

| Event | Pressure charge | Mutator allocation | Collector work |
|---|---|---|---|
| Create a thread's first nursery | Initial slab capacity | Zero until used | None |
| Allocate in a nursery | Capacity of any newly acquired slab | Aligned object extent | None |
| Allocate in stable space | Capacity of any newly acquired slab | Slot stride, including reused holes | None |
| Rebuild an empty nursery after GC | Zero | Zero | Cursor setup |
| Promote a young survivor | Zero | Zero | Promoted bytes |
| Evacuate an old survivor during full GC | Zero | Zero | Old copied bytes |

Charge cached and oversized slabs at their acquired capacity. Exclude
immortal storage from the collectible heap figures. Count object headers
and allocation padding in occupied bytes. Exclude unused slab tails, slab
metadata and free slots. These figures measure managed storage, not RSS.

#### Pressure and request lifetime

At a committed safepoint, select work from the pending actions and consume
those actions while requesters are quiescent. Clear them before collection
begins. A request posted during collection stays pending for the next poll.
Rearm forced collection after servicing the poll. A bare poll produces no
sample and leaves the measurement interval open.

After all source borrows expire, release slabs from every nursery, including
retired threads' heaps. Call `BumpHeap::reset_after_collection()` only for
live threads. Preserve the heap address, pool, allocation offset and pressure
binding. Acquire the empty replacement slab without charging it. Charge
later expansion normally. A new thread adds capacity that the VM retains
until collection even if the thread exits immediately. Charging its first
slab prevents a succession of short-lived threads from bypassing pressure.
Rebuilding a live thread's cursor replaces capacity just released.

| Budget | After minor | After full |
|---|---|---|
| Shared in 10b.1 and full-only builds | Preserve all charges | Reset |
| Nursery with automatic scheduling in 10c | Reset | Reset |
| Stable with automatic scheduling in 10c | Preserve all charges | Reset |

#### Measuring occupied space

Expose the existing [bump heap calculation](../src/memory/bump_heap.h)
as `bytes_used()`. It combines the current cursor with earlier slabs and
dedicated allocations. Sum all young heaps before retirement. Each collection
empties the nursery, so this sum gives the interval's young allocation volume
without another instruction on the allocation fast path.

Each [stable heap](../src/memory/stable_heap.h) maintains cumulative
allocated and retired bytes. Add the slot stride once per successful
allocation, including oversized slots. Add retired strides during sweep
before releasing empty slabs. Use heap-local counters under the existing
allocator serialization. Expose `allocated_bytes()` and derive
`bytes_used()` as allocated minus retired. The VM sums allocated bytes across
all heaps, including those retained after thread exit, and subtracts the
previously recorded allocation total (initially zero). This counts reuse even
when occupancy returns to its previous value.
Neither counter resets at collection.

#### Collection samples

The VM measures each completed collection. The policy receives a value
with no borrowed heap pointers.

```cpp
struct CollectionSample
{
    CollectionKind kind;
    uint64_t young_allocated_bytes;
    uint64_t stable_allocated_bytes;
    uint64_t promoted_bytes;
    uint64_t old_copied_bytes;
    uint64_t old_bytes_after;
    uint64_t stable_bytes_after;
    std::chrono::nanoseconds mutator_duration;
    std::chrono::nanoseconds collection_duration;
};
```

Use a monotonic clock. Measure mutator elapsed time from the previous
resumption to collection entry, starting the first interval with VM allocation
accounting. Capture allocation totals before tracing. Time collection from
the start of collector work through weak repair, any stable sweep, source
retirement and cursor rebuild. Exclude verifier and test observer time from
both durations. Keep clock reads at collection boundaries and around any
active test observer.

For a minor, old heap growth equals promotion volume and old copied bytes
are zero. For a full collection, classify each first copy by its source
generation before forwarding at the [evacuation boundary](../src/gc/evacuation_destinations.cpp).
Count aligned destination allocation extents for young sources. Use the
[allocation size](../src/memory/heap_object_copy.cpp) rather than the
possibly smaller byte range copied by `memcpy`. Subtract promotions from
the fresh old heap's occupancy to obtain old copied bytes. Aliases count once.

Read old and stable occupancy after collection. Only a full collection
establishes the live footprint. A minor leaves unswept old and stable
objects in place, including some garbage.

`CollectionPolicy::completed(const CollectionSample &)` updates pressure
and records the sample in VM-owned `CollectionStatistics`. Keep the latest
sample, counts and cumulative byte and duration totals overall and by kind.
Occupancy is a snapshot. Never sum successive snapshots as allocation volume.
Keep storage bounded with no dynamic allocation or sample history.

#### Using the measurements

For later tuning, Kirisame, Shenoy and Panchekha propose a square-root rule
in [Optimal Heap Limits for Reducing Browser Memory Use](https://arxiv.org/abs/2204.10455)
(2022, sections 4–5). Their model gives extra allocation headroom above
live memory of `sqrt(L * g / (c * s))`, where `L` is live bytes, `g` is
allocation throughput, `s` is collection throughput and `c` controls the
memory versus CPU tradeoff. The model estimates collection time as `L / s`.
[Figure 4](https://arxiv.org/pdf/2204.10455#page=11) separates live memory,
allocation bytes and elapsed time, and collection bytes and duration.
Keep the raw measurements so later estimates can smooth bytes and durations
separately. For CloverVM, substituting measured full collection time for
`L / s` gives candidate headroom `sqrt(g * full_duration / c)`.

| Derived measurement | Calculation |
|---|---|
| Full live footprint | Old plus stable occupancy after full collection |
| Allocation throughput | Young plus stable allocation divided by mutator duration |
| Nursery survival fraction | Promoted bytes divided by young allocation |
| Minor evacuation throughput | Minor promoted bytes divided by minor duration |
| GC time fraction | Collection time divided by combined mutator and collection time |

Use matching intervals and leave ratios undefined when the denominator
is zero. Adaptive limits, smoothing and background sampling are future work.

## Object and Storage Categories

### Movable VM Objects

Ordinary Clover/Python objects become movable by audited layout family.
New movable objects start in young heaps. Survivors move into the shared
old heap and can move again at each full collection.

Interpreter and VM-internal code may use direct managed object references while
the object is protected by ordinary managed-root rules. A direct address exposed
outside managed execution requires permanent stable placement before exposure
and lifetime protection, except for the restricted scoped string-access option
below.

### Stable GC Participants

Objects that require stable addresses are not outside GC. They remain trace
sources and targets, may require remembered-set barriers for nursery references,
and may be collectible by a non-moving policy. Examples include native handle
storage, promoted objects, and permanently stable backing storage. CPython
extension-owned bodies are different: their managed indirection terminates at
stable `PyObject *` wrappers, as specified in the separate wrapper design.

## Copying Collection Shape

The ordinary managed heap should be designed around evacuation: live objects in
the selected moving spaces are copied to new storage, and every root or heap slot
that referenced the old address is rewritten to the new address before
execution resumes.

A moving collection has three broad phases.

1. Stop mutators, publish roots and freeze the moving inputs. Prepare any
   stable slabs selected for sweep.
2. Trace to strong closure, copying selected moving objects and repairing
   incoming strong slots as they are encountered.
3. Finish deferred weak repair. Complete retirement before reusing storage
   or resuming mutators.

The evacuation algorithm uses one explicit double-ended work queue. Full
collections start from roots. Minor collections also seed remembered owners.
Strong edges copy their selected moving targets into destination storage,
install source forwarding, and enqueue every newly copied object. Pop each
object before scanning its strong slots, copying/forwarding children and
repairing references as they are visited. A later encounter with a forwarded
source only repairs the incoming slot; it does not copy or enqueue again.

Layout code enumerates [weak repair units](gc-weak-repair-units.md) during
scanning. Resolve uncollected, forwarded or already marked stationary targets
immediately. Defer only unresolved units until strong closure. Weak edges
never establish liveness. In stage 10 a single remembered-owner set covers
strong and weak stores from old, stable and immortal owners to young targets.

Moving and stable destinations enter the same queue. Stable placement never
exempts a copied object from scanning. A moving child reachable only through
a newly stable object must also be copied and its incoming slot repaired.
Drain the queue and finish scanning the active object before completing
weak repair. Keep source storage valid throughout repair.

The work queue drives scanning independently of slab order. Bump allocation
needs no occupancy bits. Stable sweep uses its own bitmaps. A wide live graph can create a large pending
frontier even though processed objects leave the queue.

Destination storage grows by acquiring slabs without relocating earlier copies.
Each object is copied and forwarded independently. Overflow storage is reached
through the owner's ordinary strong reference, with no adjacency guarantee.
Co-placement of owner and backing storage remains a possible locality
optimization. Young-only and full
moving-source selections use the same single-object evacuation contract.
See the [adapter design](gc-collector-heap-adapter.md) for the concrete contract.

Collector-only allocation during slot enumeration is allowed provided it cannot
trigger collection or mutator execution and cannot invalidate the object/slots
being scanned. Failure to allocate destination slabs, work-queue storage, or
required copying metadata is fatal in the initial design: terminate, do not
attempt rollback or resume with a partially rewritten heap. Slab rollover is
normal growth, not exhaustion. No whole-heap reservation or live-size prepass
is required by this policy.

The collector must be able to enumerate and update precise slots, not just
discover object identities:

- managed stack slots and accumulators;
- VM/runtime roots;
- ordinary object fields and backing arrays;
- remembered old-to-young references for minor collections;
- CloverVM C API handle storage;
- stable objects that expose trace/update hooks.

Objects in stable storage are not copied by this ordinary evacuation path. They
are still part of the traced object graph if they can reference or be referenced
by movable VM objects.

## Heap Object Metadata

The collector keeps object-layout metadata separate from GC state and extends
the existing native-layout descriptor system rather than introducing a second
GC descriptor framework. The authoritative descriptor query, size, contiguous
slot-span, weak-reference, teardown, and copy-policy design is in
[Native Layout Descriptors](native-layout-descriptors.md).

In summary, one descriptor lookup and per-object query report allocated and
copy byte extents plus an optional contiguous strong owned `Value` span. Raw
backings copy their full byte extent without scanning their payload as pointers;
lazy instances copy only their initialized prefix. Custom scanners remain
separate from an absent or empty ordinary span. Those ordinary strong
slots support tracing and in-place repair. Weak units are enumerated
separately during scanning. Deferred repair follows strong closure. An
ordinary weak object still retains its strong `shape` slot.

`Instance` retains lazy inline-slot initialization. Its allocated-size query
uses the current shape's inline capacity, while the header property slot count continues to describe only the initialized inline prefix.
Shape-derived queries require forwarding-safe metadata access before
ordinary slot repair; see the layout document's
[extent source contract](native-layout-descriptors.md#extent-source-invariant).

A later optimization may shrink a class's generous initial inline capacity to
the maximum inline-slot frontier reached by its instances at the shrink point.
Existing inline locations remain unchanged, and subsequent growth beyond the
reduced capacity uses overflow storage. Evacuation can reclaim excess reserved
bytes from surviving young instances by allocating the reduced extent and
copying their initialized prefix. Profiling policy and shape-transition updates
are future work, detailed under
[instance capacity shrinking](native-layout-descriptors.md#future-instance-capacity-shrinking).

The GC-specific object state needed for ordinary copied objects is much smaller:

- normal versus forwarded state;
- per-object NonMoving state, orthogonal to generation;
- forwarding target when the object has been evacuated.

The [eight-byte header](gc-object-header.md) has one byte of GC state, one
byte of native layout ID, a generation byte, a reserved byte and a 32-bit
property slot count.
Forwarding replaces the entire header with the destination address and the
source generation in bits 0–1. Bit 2 indicates NonMoving in a normal header.
Pointer tags in bits 3–4 identify forwarding. Bits 5–7 are spare in normal
headers. The VM marks stable and immortal allocations NonMoving.

The GC state must represent generation/remembered state and any state required
by the eventual old-generation and stable-heap collection policies. Allocation
space and the per-object NonMoving bit must agree: objects in stable storage
never move. A layout's initial policy is not the lifetime policy of every
instance; a movable string/backing can later be promoted to stable storage and
marked NonMoving before its address is exposed. Do not mark a nursery source in
place and then discard its storage. Reference repair completes before exposure;
the old source remains movable/forwarded and the destination is NonMoving.
Future pin bits/counts are separate, deferred work, not implemented by this bit.
Export accounting still protects lifetime and prevents address-invalidating
operations; its representation remains a separate storage/API concern.

The forwarding target can be written into the from-space object itself after
the object has been copied. A reference repair path can then recognize a
forwarded object and replace the old address with the forwarding target.

For copied generations, classic white/grey/black mark bits do not need to live
in every object header. The states are implicit:

```text
not forwarded in from-space = white
forwarded but not scanned = grey
forwarded and scan complete = black
```

The grey/black distinction is represented by the work queue and the active scan,
not an allocation frontier or additional header bits. Forwarded destinations
awaiting or undergoing scanning are grey; completed objects are black. The same
rule applies to ordinary and stable destinations. Popping a queue entry starts
its scan; it is not complete until all of its strong slots have been processed.

The generational policy uses the existing object-level generation state:

```cpp
enum class HeapGenerationState : uint8_t {
    Young         = 0x01,
    Old           = 0x02,
    OldRemembered = 0x03,
};
```

`OldRemembered` means the object is old and may contain young references, so
minor GC must scan it. The state is conservative: an object may remain
`OldRemembered` after a young reference is overwritten until a minor collection
rescans it and clears the state.

Forwarding is a temporary evacuation representation, not a fourth generation.
It replaces normal metadata but preserves source generation, even when the
destination belongs to a different generation. `OldRemembered` remains an
object-level barrier fact; a forwarded source retains its pre-copy generation.
Layout inspection, source selection, and weak repair must follow the
[destructive-forwarding contract](gc-object-header.md#destructive-forwarding-contract).

## Inline cache references

**Decision for tracing reclamation, 2026-12-12.** Every active managed
reference in a populated inline cache is a strong outgoing edge of its
`CodeObject`. Visit each writable cell during strong scanning, including
pointer-valued shape keys, guards, targets and active plan fields in all eight
[cache families](native-layout-reference-audit.md#codeobject-cache-fields).
Skip inactive union arms, immediate keys, sentinels and native pointers.
Visit already owned keyword names once. Movement rewrites these same cells.
Generational barriers record the code object on strong stores to young targets.

A live cache can retain a class or function graph until replacement or clearing.
Unreachable cycles are collectible. A retained invalid validity cell must still
cause a cache miss. Semantic invalidation remains independent of reclamation.

This contract applies from the first cache fill. It closes the former
[RC lifetime defect](gc-stable-heap-and-weak-repair-gaps.md#1-deferred-rc-validity-cell-defect).

## Shape transition ownership

Every transition strongly traces its name and its explicit, non-null target.
When adding a new ordinary property to an instance or module, install an
inverse delete transition to the source shape. This is safe only for a fresh
append with no descriptor flags. Reactivating a latent descriptor or deleting
another property must preserve descriptor order through ordinary derivation.
Clones start with no transitions. A live inverse edge retains the source graph
and full tracing collects unreachable cycles.

## Generational Barriers and Minor Collection

These requirements start with the [stage 10 generational rollout](generational-copying-gc-implementation-plan.md#10-introduce-generational-collection).
They also govern full collections once the runtime holds remembered records.

Young collections evacuate live young objects and update references from roots
and remembered old objects. They must not scan the entire old generation.
Old-to-young stores therefore need a remembered-set barrier, even though the
collector itself is stop-the-world.

The simple first policy is immediate promotion: every live young object that
survives a minor collection is copied out of the nursery and becomes old. The
normal destination is the ordinary old generation; objects selected for direct
stable promotion go to the stable heap and are treated as old for generational
barriers. Export shadows can instead provide stable data without relocating the
original. Dead young objects are not copied. After the minor collection, the
nursery can be reused wholesale.

Keep source mappings alive through strong closure and weak repair. Drop
the collection-local index before recycling the source slabs. See the
[routing and lifetime contract](gc-copying-adapter-readiness.md#collection-routing-and-space-lifetime).

Minor collection should evacuate the full young generation reachable from roots
and remembered old objects. Promoted objects should normally end the collection
with old-to-old references to other promoted young survivors. New old-to-young
references after the collection are created by later heap stores and recorded by
the write barrier.

The [generational write barrier contract](generational-write-barriers.md)
defines how allocators publish new owners and how mutators protect direct
and bulk stores. Recording an old owner once covers all its traced slots.
The `Old` to `OldRemembered` transition prevents duplicate entries.

With `CLOVERVM_ENABLE_GENERATIONAL_GC` enabled, the VM owns one remembered
set for immortal allocations and one per thread. Each `ThreadState` borrows
its set. Thread exit leaves the set in the VM inventory alongside the
thread's heaps. If multiple threads
can write the same old object in a future no-GIL implementation, the
`Old -> OldRemembered` transition must become atomic so only one thread
records the object.

During stop-the-world minor GC, the collector scans the remembered sets for all
threads. For each remembered old object, it scans and updates references using
the layout descriptors. With the initial en-masse promotion policy, every live
young target found by roots or remembered old objects is promoted during the
minor collection. After the remembered object has been scanned and repaired, the
collector clears its remembered state back to `Old`; future old-to-young stores
rebuild remembered-set entries through the write barrier.

The standalone `gc::RememberedSet` component uses a singly linked owning
chain of fixed 4 KiB blocks, each containing one owning link, a sealed count,
and 510 owner pointers. A borrowed current-block cursor and its hot used count
delimit the active prefix. Blocks before the cursor use their sealed counts and
may be partial; blocks after it are spare capacity. The current block always
uses the container's count, not its own possibly stale/uninitialized count.
Append reuses the next block or allocates one without relocating prior entries.
Pointer cells are initialized only when appended and are never globally cleared.
Iteration stops at the active cursor, ignoring stale cells in cached blocks.

Appending into the current block is inline. An `unlikely` empty/full-block check
calls `advance_block_slow()` only for initial allocation or rollover, including
rollover into a cached spare block. The generic post-store `record_store()` helper
delegates to `record_unremembered_owner()`: that primitive requires a valid,
non-forwarded owner in exactly Old state, appends it, and sets OldRemembered.
It does not check tags or child generation and permits conservative recording.
Store callers can hoist known facts and choose their rejection order before
calling the primitive; no combinatorial mode-template API is introduced.
Rollover seals the old current block with its used count before advancing. No
sealed-count access is added to ordinary append.

`RememberedSet::reset()` changes recorded owners from `OldRemembered` to
`Old`, then resets the cursor and count while
retaining the block chain for reuse. Destruction requires no outstanding records
and frees blocks iteratively without touching inactive owner pointers. Peak block
capacity is retained by reset; handoff may relinquish spare capacity as described
below. Trimming is separate work.
The container is non-copyable/non-movable and single-writer; all participating
sets must be consumed under one collection/reset protocol.

`adopt_from(std::move(source))` supports serialized, consuming handoff between
distinct sets. It detaches the receiver's spare chain (its entire cached chain
when empty). A nonempty receiver seals its current block and links in the
source's entire chain, including source spares; an empty receiver installs that
chain as its head. It adopts the source cursor/count. The source receives the
receiver's displaced spare chain with an empty cursor. Existing receiver active
entries remain in place. An empty source is a no-op. General move
construction/assignment remain deleted.

Handoff performs constant pointer/count work without allocation, deallocation,
entry copying, owner traversal, or header access. Partially sealed blocks in the
middle of the chain make this possible. Entry addresses and OldRemembered flags
remain unchanged. The source may be reused or destroyed; destruction can free
the displaced receiver cache, never either set's transferred active blocks. This
cache exchange avoids retaining one extra receiver block on every fresh-source
handoff/collection cycle with only one active entry. The receiver
eventually clears owner flags after collection. Reset need not clear sealed
counts: they are ignored until overwritten when a block is sealed again.

Tests preserve entry-cell addresses through handoff and verify spare-chain exchange,
append after a partial splice, reset/refill/resealing, and collection after source
destruction.

A full collection resets every set before the first root of the moving trace,
which can immediately forward an owner. The full trace derives liveness from roots
and promotes all nursery survivors. Shutdown and bootstrap cleanup reset the
sets before stable sweep. In all three paths every recorded header is still
valid and unforwarded at reset. A minor collection must wait until strong
closure and weak repair finish before resetting the sets.

The [VM retirement fixture](../tests/test_thread_state.cpp) uses allocation
records for stable owners and seeds a promoted owner's record directly.
With `CLOVERVM_ENABLE_GENERATIONAL_GC` enabled, existing pre-store helpers
record owners in the mutating thread's set. Explicit minors consume these records.

With generational tracking enabled, configure
`-DCLOVERVM_VERIFY_REMEMBERED_SETS=ON` to run a read-only pass before
each collection, before reset or forwarding. This option defaults to off
and works in both Debug and Release. The [verifier](../src/gc/remembered_set_verifier.cpp)
indexes the VM's remembered sets in a temporary hash set. A separate
visited set lets [GraphMarker](../src/gc/graph_marker.h) traverse the
graph from the ordinary collection roots through both strong and weak
edges, scanning each discovered object once.
Remembered entries never seed traversal. Conservative and unreachable
entries are allowed.

Every reachable `OldRemembered` owner must appear in the index. An edge
from a reachable `Old` owner to a `Young` target is fatal, including weak
edges. Weak repair callbacks must expose every target without mutating the
unit when the resolver always returns `Pending`. The verifier follows each
target using its own worklist and visited set. No collector mark, forwarding
pointer or weak slot changes during this pass. Coverage depends on root and
layout enumeration and excludes objects disconnected from all roots.

For example, a weak reference may be the only path to an old instance with
a young child. A minor leaves the old instance in place, so Python can
recover it through the weak reference. The verifier checks the instance's
store even if the following full collection would clear the weak reference.

This object-level remembered policy is intentionally coarse. Large backing
stores, module globals, or other high-churn structures can later receive more
precise slot/range tracking if measurements show that rescanning the whole
object is too expensive.

The write-barrier contract is:

- every heap store that can create an old-to-young edge must execute exactly one
  appropriate write-barrier path;
- the barrier observes the final stored child value;
- the barrier may conservatively over-report old objects;
- the barrier must never under-report old objects that can point into the
  nursery.

Construction paths, young-owner stores, immediate values, and caller-proven
old-child stores may use specialized no-op paths, but the proof must be local to
the store path and must not hide a possible old-to-young edge.

## Cross-Space References

CloverVM C API handle to movable object:

```text
clover_handle -> VM-owned handle -> movable VM object
```

Live CloverVM C API handles are scanned as native roots. If a target moves, the
handle's value slot is updated. The handle itself does not need to be canonical
for the target object.

Stable participant to movable object:

```text
stable object field -> movable VM object
```

Stable objects expose updateable trace slots so the collector can discover and
repair references into moving spaces. Writes from stable objects into the
nursery obey the remembered-set/barrier policy.

Movable object to stable object:

```text
movable object field -> stable object
```

Managed tracing must understand stable objects as heap references. Stable
objects may be non-moving, but their liveness is still part of the object graph
unless they are immortal or otherwise explicitly outside collection.

Cycles that cross movable and stable participants remain part of one tracing
graph unless a particular stable category defines a different lifetime policy.

## Python Object Identity

`id(obj)` must remain constant throughout the object's lifetime and be unique
among simultaneously live objects, including across nursery evacuation,
promotion to stable storage, and any old-generation relocation. Relocation must
not be observable as a change in `id(obj)`. Returning the current memory address
is therefore insufficient for movable objects. The identity representation and
how it survives relocation remain open; this requirement does not select an
incoming-reference index or general reference indirection scheme. See the
[Python identity contract](https://docs.python.org/3/library/functions.html#id).

### Hashing and Float Identity Decision

Relocation must preserve hashes used by containers. CloverVM uses a
location-independent canonical hash for NaNs. Distinct NaN objects can remain
distinct keys despite the shared hash. Finite-float hashing still agrees with
equal integers. The general representation of Python object identity remains
a separate decision.

### PyPy Shadow Reservation Option

One option to consider is PyPy's `incminimark` shadow approach. When an identity
or identity hash is requested for a nursery object, the collector reserves a
same-sized destination outside the nursery and records it as that object's
shadow. The reported identity uses the reserved destination's address; the
object stays in the nursery until a later minor collection copies it into that
destination. This avoids forcing immediate evacuation just to obtain an
identity, and ordinary references still point directly to the object rather
than through the shadow. See
[PyPy's shadow and identity implementation](https://github.com/pypy/pypy/blob/main/rpython/memory/gc/incminimark.py#L2694-L2724).

This option relies on objects outside the nursery remaining non-moving, so the
reserved address remains valid as an identity after promotion. Clover evacuates
the old heap on every full collection, so an ordinary promotion address
cannot serve as a permanent identity. Reserving a permanently stable
destination or preserving identity independently of later addresses would
require further design. The shadow approach is an alternative
to evaluate, not the selected identity mechanism or an implementation plan.

### Sharing Identity and Export Shadows

The export-shadow direction below suggests a related `id()` option: associate
an object with a permanently stable shadow, use the shadow address as its
identity, and leave ordinary references pointing to the original until a
collection can repair them together. Identity lookup could reuse a compatible
export shadow rather than introduce general reference indirection. If identity
was observed before export acquisition, that existing identity must not change;
export and identity shadows therefore need a coherent association, not two
independently chosen addresses. Reservation size/layout, lookup repair after
movement, lifetime/reclamation, and whether these shadows can actually be shared
remain open. Reserving a permanently stable identity destination could avoid
depending on non-moving ordinary old storage, but is not yet a selected scheme.

## Stable JIT Metadata and Compiled Constants

Shapes and validity cells are compiler-facing identity metadata and are
allocated from dedicated non-moving stable pools. Generated machine code may
embed their addresses directly. Every compiled code object also records those
addresses in a stable-metadata array; the collector treats that array as the
authoritative lifetime and tracing boundary for metadata referenced by code.
Pool entries may be reclaimed and their addresses reused only after no runtime
object, IC, compilation session, or executable compiled code references them.

Managed Python constants remain movable. Each compiled code object owns a
separate constant array whose slots have stable addresses but whose `Value`
contents are traced and rewritten by the collector. Machine code reaches these
slots through PC-relative loads and must not embed the current managed-object
pointer as an immediate. Collection therefore updates constant slots without
decoding, rewriting, or making instruction pages writable.

The JIT backend records both kinds of reference during emission, and compiled
code verification checks that every embedded stable-metadata pointer is listed
and every managed constant use names a traced slot. Compiled code and both
arrays remain alive as one lifecycle unit. Stable-pool entries that themselves
own managed references participate in ordinary precise tracing even though the
entries are not relocated.

## Native API Layers

There are two current native-facing APIs with different contracts. They should not be
collapsed into one handle model.

### Intrinsic API

The intrinsic API is VM-internal. Intrinsic functions expose raw `Value`
directly and are meant for trusted runtime helpers and builtins that participate
in CloverVM's internal calling convention.

This API has the weakest boundary guarantees:

- raw `Value` may contain direct pointers to movable VM objects;
- intrinsic code must not keep unrooted values across safepoints;
- intrinsic code must not store `Value` outside VM-owned rooted storage unless
  the storage participates in managed tracing/update;
- intrinsic calls should be treated as part of the VM implementation, not as an
  external extension ABI.

If an intrinsic can allocate, call back into Python, trigger collection, or
otherwise reach a safepoint, its live values must be visible through ordinary VM
roots, managed frames, or explicit VM-rooted handles before the safepoint.

### CloverVM C Extension API

The CloverVM C extension API uses `clover_handle`. This is the preferred native
extension surface for Clover-specific modules. This name is intentional: in a
moving collector the API value is a handle to VM-owned storage, not the VM value
representation itself.

Unlike the intrinsic API, this API may call helpers that allocate and trigger
collection. Therefore `clover_handle` cannot remain a raw copy of movable
`Value` bits in a moving collector. It must become an opaque VM-managed token or
handle that the active `clover_context` can trace and update.

The CloverVM C API does not need to preserve handle identity. If the same VM
object is exposed twice as `clover_handle`, the two `clover_handle` values do not
need to compare equal unless a specific API function promises that. Extension
code should treat `clover_handle` as an opaque value handle, not as an identity
pointer.

This weaker contract avoids the cost of a global canonical wrapper table for
ordinary Clover-native extensions. `clover_handle` can be an opaque pointer to
VM-owned handle storage. The handle storage is scanned and updated by the GC,
but it does not need to be canonical for object identity.

Ordinary `clover_handle` values are transitory handles, valid only for the
active API entry that produced or received them. Persistent native roots are
explicitly deferred and are not specified by this design.

### CloverVM C API Handle Storage

The representation and storage design is specified in
[Indirect Native Handles](indirect-native-handles.md). The public
`clover_handle` is an opaque machine word.

A handle is internally a pointer to a rooted
`Value` slot. Incoming arguments use their existing managed frame slots. Values
created through the C API use fixed storage in that frame and then stable,
managed `HandleChunk` objects linked through the final cell of each chunk. The
collector updates the slot when its target moves; the handle pointer itself
remains unchanged.

Transitory `clover_handle` values are owned by the active native call and
`clover_context`. Native code must not retain them in globals, module state,
native heap allocations, callbacks, or any other storage that outlives that
call. A future persistent-root API will be designed separately when an existing
native-module use requires it.

```text
clover_handle
  -> rooted Value slot
       storage -> managed native frame or stable managed HandleChunk
       value -> movable VM object or immediate Value
       lifetime -> active native call
```

Every CloverVM C API function resolves the opaque handle and then reads or
updates its value slot:

```text
clover_* API(ctx, handle)
  slot = resolve_handle(handle)
  read or update *slot
```

A valid active `clover_context *` and handles produced for that context are API
preconditions. Null, fabricated, foreign, stale, or otherwise invalid handles
are extension misuse; runtime validation is not part of the contract.

When a CloverVM C API operation stores a value into VM-owned storage, it stores
the underlying managed value, not the `clover_handle` itself. For example, a
future `clover_list_set_item(ctx, list, index, item)` would resolve `item`
through its handle and then perform a normal managed list store
with the collector's write barrier. The list would not retain the transitory
handle, and the native extension could not keep using `item` after the call
returns.

The same object exposed twice may receive two distinct `clover_handle` values.
That is allowed unless a specific CloverVM C API function documents identity
semantics. Extension code must use API operations for equality, hashing, and
object behavior rather than comparing handle pointer values.

Native code must not rely on transitory handles surviving after the current API
entry returns. Persistent native roots remain deferred.

### Prospective CPython Limited API

The collector must support the following requirements without owning the full
interop design:

- a C-visible `PyObject *` has stable identity for its promised native lifetime;
- a stable wrapper for a VM object contains an updateable reference to the
  movable managed target;
- positive native wrapper references act as strong collector roots;
- extension-owned bodies contain stable `PyObject *` references rather than
  direct pointers to movable managed objects;
- the collector traces and updates wrapper target slots, without scanning or
  applying Clover write barriers inside opaque extension-owned bodies.

The wrapper ABI, canonical identity table, native refcount mechanics, and call
adapters live in
[CPython Limited API Stable Wrappers](cpython-limited-api-stable-wrappers.md).

## Stable Buffer Exports

Some APIs expose raw memory rather than just object identity. Examples include:

- buffer protocol exports;
- raw bytes or string data;
- typed array storage;
- memoryviews;
- internal native fast paths that temporarily need a direct storage address.

Exports use explicit storage export and stable-placement rules. Temporary string
access through the CloverVM C API may instead use the scoped callback described
below:

```text
object
  -> backing storage
       export_count
       permanently non-moving before the address is exposed
```

Before an export exposes an address, the allocation actually supplying that
address must reside in stable storage. It need not be the original managed
object: an immutable export may use a stable shadow. Stabilizing an object does
not stabilize a separately allocated backing store. An active export keeps the
exposed allocation alive and prevents operations that would invalidate the
address until the export is released.

### Lifetime and Address Stability

A `clover_handle` alone does not pin its target because the handle denotes an
updateable slot rather than the target address. When CloverVM's C API, the
CPython C API, or an internal native operation needs a raw address into an object
or backing store beyond a relocation-exclusion scope, it must establish
permanent stable placement before exposing that address. The CloverVM C API
string callback described below is the restricted temporary-access exception;
querying size and copying into a caller buffer exposes no managed address.
There are no pinned objects in the nursery or any other moving space.

Stable placement persists after export release, so later collections cannot
invalidate an exposed address by moving the allocation. It does not by itself
keep the allocation alive or prevent backing-store replacement. Exports must
therefore retain the exposed allocation, count active exports where needed, and
prevent resizing or other address-invalidating operations for the promised
exposure lifetime. Acquisition and release remain scoped and nestable. These
are export/lifetime rules, not GC movement-pin state.

Stable shadows and backing stores that contain managed references expose
precise trace/update slots. Their references into moving spaces are repaired
during collection, and nursery references obey the remembered-set barrier
contract.

### Preferred Buffer Export Direction: Stable Shadows and Backing Stores

For immutable inline data, create or reuse a stable shadow containing a copy of
the exported contents. Keep ordinary managed references pointing to the original
object and use an identity-style lookup to find its shadow for subsequent
exports. The copy is not published as a second canonical Python object, so
acquiring an export does not split Python identity or require immediate incoming
reference repair. This works for nursery and ordinary old originals alike.
Only immutable contents may be duplicated this way; copying an object's mutable
attributes or metadata does not make those copies authoritative.

A data-only shadow is not automatically a valid full object destination. Only
a compatible full allocation with current object metadata could become the
canonical destination at a later collection that can repair all aliases. That
transition is optional and must preserve any previously observed identity and
the existing exported address. A minor collection alone cannot repair arbitrary
incoming references to an old original.
Export lookup must remain valid when the original moves; its metadata must not
retain dead originals forever. Exports retain the stable shadow for their
promised lifetime. The lookup and reclamation mechanisms remain open.

Strings and bytes illustrate immutable byte storage. Tuple-like inline storage
contains managed references: any live shadow slots must participate in tracing,
reference repair, and remembered-set policy even though the sequence itself is
immutable. This is an internal storage distinction, not a claim that tuples
implement the Python buffer protocol.

For mutable out-of-line storage, keep one authoritative backing allocation.
At a safepoint, copy/move it into stable storage and update the owner's backing
reference and every other accounted-for alias before resuming access. This path
is valid only when all such aliases are known and can be repaired; outstanding
raw pointers cannot silently be invalidated. It preserves the managed owner's
identity and needs no tracing collection merely to perform that transfer.
Exports prevent subsequent resizing/replacement for their lifetime. Exact alias
accounting and synchronization remain storage-specific design work.

Neither preferred acquisition path inherently forces a minor or whole-heap
collection. Allocation may still trigger collection under normal policy, and
mutable transfer still pays safepoint coordination and copying costs. The
shadow/lookup, ownership, and storage contracts need concrete design before
implementation.

### CloverVM C API String Access Options

The CloverVM C API may offer two alternatives to exporting a stable pointer for
string access. These options do not require promotion of the string or its
backing store merely to access its contents.

**Scoped callback access.** The API roots the string and invokes a native
callback with a read-only data pointer and byte length inside a
relocation-exclusion scope. The pointer is valid only during that callback and
must not escape it. The callback must not re-enter the VM or allocate through
the VM, including indirectly through other API calls or Python callbacks.
Native work that cannot re-enter the VM is allowed. The C surface uses a callback
and caller context; a C++ convenience wrapper may accept a lambda.

Any encoding conversion or other preparation that needs VM allocation finishes
before entering the scope. The API derives the pointer only after entering the
scope and re-reading the rooted reference. The allocation remains alive and
cannot move until the callback returns. Exclusion must prevent relocation by
other threads as well as collection initiated by the current thread. The runtime
must enforce the no-re-entry/no-VM-allocation restriction rather than permit
allocation and silently defer collection. How exclusion and enforcement are
implemented remains open.

**Query size and copy.** The caller queries the required byte count for a chosen
representation, allocates its own buffer, and asks the API to copy into that
buffer with an explicit capacity. No pointer into managed storage escapes the
operation. The caller owns the copied bytes and may retain them across VM calls
and collections. The copy operation must check capacity before writing; the
size query and copy must agree on encoding and whether any terminator is included
in the required capacity. Embedded NUL bytes must be handled through explicit
lengths. Exact API signatures and insufficient-capacity reporting remain to be
specified.

The string handle remains subject to the ordinary active-native-call lifetime
rules across the size query and copy. Each operation roots any managed state it
needs across safepoints. An internal copy loop must likewise protect its source
address from relocation while reading it.

### Whole-Object Stable Relocation

The preferred buffer acquisition paths are the stable-shadow and backing-store
paths above. Whole-object relocation is a separate option for APIs that truly
require the original allocation to become stable; it is not required merely to
expose compatible buffer data. If used, its acquisition path is:

1. Publish updateable strong roots for the allocation to be exposed and any
   managed values needed across the safepoint.
2. If that allocation is in the nursery, reach a safepoint and run a full minor
   collection. Establish its stable destination before root scanning so any
   first encounter selects that destination. Promote it directly into the stable
   heap, mark the destination NonMoving, and enqueue it in the unified copying
   work queue; other nursery survivors
   follow the ordinary promotion policy and enter the same queue. Drain it to
   closure, repairing outgoing references. The nursery is fully
   evacuated and can be reused wholesale only after that work completes.
3. If the allocation is already in the ordinary old generation, relocate it into
   the stable heap at a safepoint before exposure. This path must repair all
   references to it, including incoming heap references, and initialize the
   stable destination as NonMoving; a minor collection's
   roots and remembered sets alone do not suffice for an old target. The exact
   mechanism for this old-to-stable relocation remains open.
4. Complete reference repair before mutators resume. Re-read the updated rooted
   reference and only then derive and return the raw address. Never retain an
   address derived before relocation across the safepoint.

Allocations already in permanently non-moving storage need no relocation.
CPython extension-owned bodies are allocated in stable storage from the start,
as specified in the separate wrapper design. Frequently exported managed storage
may also be allocated directly in the stable heap.

## Write Barrier Implementation Lessons

A minimal remembered-set experiment showed that the barrier is not free, but it
is not a deal breaker if the hot-path entry points are shaped carefully.

The correctness policy can be shared:

```text
old owner stores young child -> remember old owner
```

The hot implementation should not force every caller through one generic helper.
Different stores know different facts, and the barrier API should expose those
facts so irrelevant checks disappear from common paths:

- a `Value` store should skip immediates and immortal targets before computing the
  owner or checking generation state;
- a caller that already proved the child is collectible should use a
  known-collectible entry point and skip repeated tag/pointer validation;
- a caller that already has `ThreadState *` should pass it to the barrier;
- a caller without `ThreadState *` may lazily call `active_thread()`, but only
  after proving that the store really needs to record an old-to-young edge;
- `ValueArray<Value>` should use a single-cell fast path;
- composite value arrays, such as dictionary entries, should scan their value
  cells, compute the backing owner only if at least one cell is collectible, and
  then reuse the same owner for all remembered checks.

This matters for dense container writes. A list item benchmark that writes only
small integers should not pay for remembered-set insertion or thread-local state
lookup. Profiling confirmed that the hot cost was not TLS lookup: the benchmark
never reached the actual record path because the stored values were immediates.
The cost came from entering a generic element barrier and doing owner/backing
and generation-shaped work before rejecting the immediate value.

Factoring the helper so `ValueArray<Value>` rejects non-refcounted values first
recovered a meaningful part of the regression, but the list item write path
still remained visibly slower than the no-barrier baseline. The lesson is that
shared barrier tests and shared correctness policy are good; a single shared
hot-path implementation is not. Barrier entry points should be small and
specialized by caller knowledge, with the generic helper reserved for callers
that really do not know more.

Module globals are the first likely refinement. If module slot storage can keep
a cheap remembered bit close to each slot, then a global write of a young value
into an old module should record the exact slot instead of remembering the whole
module object:

```text
remembered module slot entry:
  module object
  slot index
```

The per-slot remembered bit is the duplicate-entry guard for that slot. Minor GC
can scan only the recorded module slots, update copied young targets, and clear
the slot bit when the slot no longer contains a young reference. This keeps
module global churn from forcing every minor GC to rescan all module storage.

The first generational collector should remember whole module objects or
use a dirty-module list. Avoid making modules permanent roots or scanning
all modules on every minor collection.
More precise module-slot entries should wait until profiling shows module
scanning is a material minor-GC cost.

## Open Questions

- How is Python object identity represented so `id(obj)` remains unique among
  live objects and stable across every relocation?
- Should NaNs use relocation-stable per-object identity hashes or bit-pattern
  hashes, and should float identity semantics change independently? Account for
  same-payload NaN collisions without implicitly changing `is` or `id()`.
- How are export shadows indexed, rooted, repaired after original movement, and
  reclaimed, and can their storage/lookup be shared with `id()` shadows?
- What alias and synchronization contracts permit mutable backing-store
  transfer at a safepoint without a collection?
- If whole-object nursery-to-stable relocation is needed, can it avoid the full
  minor collection required by the baseline relocation path?
- How is ordinary old-to-stable relocation implemented, including discovery and
  repair of all incoming references?
- Which storage classes support raw exports, and when should they allocate
  directly in stable storage rather than promote on first exposure?
