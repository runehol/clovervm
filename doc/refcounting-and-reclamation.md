# Refcounting and Reclamation

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Deferred reference counting, zero-count processing, roots, safepoints, and slab release |
| Owning layers | Runtime ownership, thread state, managed frames, allocator, and reclamation |
| Validated against | Relevant allocator and collector contracts at `1ee26bd2` (2026-12-12) |
| Supersedes | N/A |

Deferred RC is the running VM's lifetime authority. This document describes
that build. The [transition plan](generational-copying-gc-implementation-plan.md#8-transfer-lifetime-authority-to-tracing)
introduces a separate full-tracing build and retires RC and the ZCT before
production movement.

Managed frame slots borrow values. Owning heap stores retain the incoming
reference and release the overwritten one. Native `Owned` locals also hold
references. The current single-threaded VM uses plain refcount operations.

Reclaimability is determined by allocation heap and pointer tag, not by the
semantic type of the object. Objects allocated from a `ThreadState`'s
thread-local refcounted heap are reclaimable and use the refcounted pointer tag,
currently `value_refcounted_ptr_tag == 0x10`. VM startup objects, code objects,
modules, and other long-lived runtime objects may still be reclaimable if they
are allocated from a thread-local refcounted heap.

The global immortal heap is not reclaimable. Objects allocated there use the
non-reclaimable pointer storage class, currently represented by
`value_interned_ptr_tag == 0x08`, have `refcount == -1`, never enter the ZCT, and
are skipped by the reclaimable-object lifecycle. The current
`value_interned_ptr_tag` couples two concepts: interned value semantics, where
pointer equality implies value equality, and immortal lifetime, where the
allocation is never reclaimed. The implementation may keep them tied together
for now, but the design should name the concepts separately so later storage
classes do not inherit the wrong semantic assumption.

A decrement to zero queues the object for later validation. At a committed
safepoint the VM checks the queue against published roots and also discovers
recent allocations through tracked slab bitmaps. An object can have zero
heap owners and still be live in a frame.

## Zero Count Table Semantics

The zero-count table holds candidates awaiting validation. An object can
regain a positive count while queued. The next safepoint checks its current
count and root membership.

An object that is in the ZCT and is also found in a managed stack root is still a
zero-refcount object. It is only temporarily protected by the current stack
state, so it must remain in the ZCT and be tested again at the next safepoint.
Removing it from the ZCT would be incorrect: when the stack reference later
disappears, no heap `DECREF` will necessarily occur to re-add it.

ZCT processing should therefore compact surviving candidates in place:

```c++
size_t scan = 0;
size_t keep = 0;

while(scan < zct.size()) {
    HeapObject *obj = zct[scan++];

    if(obj->refcount() > 0) {
        obj->set_lifecycle_state(HeapLifecycleState::Normal);
        continue;
    }

    if(roots.contains(obj)) {
        zct[keep++] = obj;
        continue;
    }

    obj->set_lifecycle_state(HeapLifecycleState::Reclaiming);
    reclaim(obj);  // May append newly-zero children to zct.
}

zct.resize(keep);
```

The scan bound is dynamic (`scan < zct.size()`) because reclaiming one object may
`DECREF` its children and append new zero-count candidates. Those candidates can
be handled during the same safepoint.

The ZCT should be represented as a contiguous array such as
`std::vector<HeapObject *>`. The scan uses integer indices, not iterators,
because appending may reallocate the underlying storage.

Newly allocated reclaimable objects start with heap `refcount == 0`. If such an
object is only ever stored in managed frame slots and is later forgotten, no
heap `DECREF` will occur to enqueue it. Therefore a valid zero-refcount object
must be discoverable by reclamation.

The implementation discovers those young objects through slab metadata rather
than eager allocation-time ZCT enqueue. As described in
[Heap Slab Allocation and Reuse](heap-slab-allocation-and-reuse.md), thread-local
heaps remember slabs that have been active since the previous reclamation, and
reclamation scans those slabs' valid-object bitmaps to discover young
`refcount == 0 && lifecycle_state == Normal` candidates. The ZCT primarily
tracks older zero-refcount objects whose stack-root protection survived a
previous reclamation, plus objects that reached zero through heap `DECREF`.

Young bitmap-discovered candidates use the same stack-root filter as ZCT
entries. If a young zero-refcount object is rooted, it transitions
`Normal -> InZct` and is appended to a ZCT so it remains discoverable after the
current stack root disappears. If it is not rooted, it transitions directly to
`Reclaiming` and uses the normal reclamation teardown path.

## Heap Object Lifecycle State

The lifecycle bits in [HeapHeader](gc-object-header.md) prevent duplicate
ZCT entries and double reclamation.

```c++
enum class HeapLifecycleState : uint8_t {
    Normal,
    InZct,
    Reclaiming,
    Dead,
};
```

The intended transitions are:

- `Normal -> InZct`: a `DECREF` reduces the heap refcount to zero and enqueues
  exactly one ZCT entry.
- `InZct -> Normal`: a safepoint observes that the object's heap refcount became
  positive again.
- `InZct -> InZct`: a safepoint finds the zero-refcount object in managed roots,
  so it is compacted into the retained ZCT prefix.
- `InZct -> Reclaiming`: a safepoint finds no heap refcount and no managed root.
- `Reclaiming -> Dead`: teardown has completed and the allocation is no longer
  a valid heap object.

`Reclaiming` and `Dead` objects must never be enqueued. Objects with the
non-reclaimable pointer storage class do not participate in this
reclaimable-object lifecycle.

Any allocation entry point that creates reclaimable objects must take or recover
the owning `ThreadState` reclamation context so zero-count children discovered
during later teardown have a well-defined ZCT destination. Newly allocated
objects are not eagerly enqueued in the ZCT; valid-object bitmap discovery finds
young zero-refcount objects that never received a heap `DECREF`. Allocation
entry points for the global immortal heap do not participate in this
reclaimable-object lifecycle.

The transitions are driven by two places:

- `DECREF` only performs `Normal -> InZct`. If a `DECREF` reaches zero and the
  object is already `InZct`, it must not enqueue a duplicate entry.
- Safepoint ZCT processing performs the `InZct` exits. A positive heap refcount
  means the object has been retained by heap ownership and can return to
  `Normal`. A zero heap refcount plus a stack root keeps the object in `InZct`.
  A zero heap refcount with no stack root moves the object to `Reclaiming`.

`Reclaiming` is useful even if memory is released immediately after teardown. It
states that the object is currently being destroyed, so child `DECREF`s,
reentrant checks, or accidental duplicate ZCT entries cannot treat it as an
ordinary zero-count object. `Dead` states that the allocation no longer contains
a valid heap object; it is available for slab accounting and eventual reuse.

RC cannot collect unreachable cycles such as a class and its shapes.
The tracing build follows the strong class edge and can reclaim the entire
cycle when no root reaches it. No trial-deletion phase is planned for RC.

## Stack Root Collection

Safepoint validation should first build a temporary set of stack roots, then use
that set as a filter while processing the ZCT.

Build one root set before processing the ZCTs and allocation-epoch bitmaps.
The collector starts each thread's walk at the FP and code in its
`PublishedFrameState`. In each frame it uses the `CodeObject` layout to
visit every initialized tagged parameter, local, temporary, and saved
continuation value, plus the tagged caller-code cell. It follows the saved
FP and caller code to the sentinel. Raw links and PCs, scalar continuation
metadata, and alignment padding are skipped.

Add the published accumulator and active code, explicit native roots, and
persistent thread and VM roots to the same set. Reclamation reads each
visited cell and inserts only refcounted pointer bits. This set protects
zero-count objects during the epoch without changing reference counts,
rewriting slots, or dereferencing candidate pointers.

The interpreter publishes the committed FP, tagged code object, resume PC,
and accumulator at a poll. Native boundaries publish FP and code in the same
state with empty PC and accumulator fields. The module initializer publishes
its own FP and layout-only code object. Return to native republishes the
enclosing frame or the idle sentinel. Debug builds validate the frame bounds
and links as the walker follows them.

Temporary call argument spans are tricky because runtime call adaptation can
place values on the stack that were not statically pushed by codegen. Examples include
tuples or dictionaries materialized for `*args` or `**kwargs` adaptation for the
concrete callee. Codegen may know the lowest argument slot it emitted, but it
does not necessarily know the full runtime extent created by adaptation.

Interpreter polls occur in committed states. At function entry, argument
adaptation is complete and `Enter` has initialized the callee frame before
the poll. On normal return, the caller FP and code have been restored and the
return value is in the accumulator. AArch64 re-entry polls after restoring
the interpreter state. Each of these paths publishes the accumulator along
with the frame. Loop-back polls remain deferred.

Do not try to support safepoints during call preparation or argument adaptation
by reconstructing a dynamic call-argument extent. That path is too subtle to
make into a reliable root-scanning contract.

Native helpers must not reach a safepoint while holding borrowed `Value`s only
on the C++ stack. Before any safepoint check, borrowed values that must remain
live must be discharged onto the Clover managed stack or otherwise owned by a
heap/native owner.

Function entry means after the callee frame is fully established and after
argument adaptation has completed. It does not mean the caller's function-call
site. This is deliberately different from the more conventional "call
safepoint" location, because call-site and adaptation state may contain transient
temporary call argument layouts that are not part of the initial root-scanning
contract.

See [Native/Managed Boundary Contracts](native-managed-boundaries.md#frame-links-across-native-re-entry)
for frame publication across native calls and re-entry.

`Enter` initializes the callee's local, temporary, and continuation slots
before they can be scanned. Within an active frame, a dead temporary may
still hold a reference and keep a zero-count object alive. Clearing a
known-dead slot earlier can reduce retention. Managed frame slots are
borrowed roots, so clearing them performs no `DECREF`.

If stale frame values become a practical retention problem, prefer eager
clearing of dead frame slots over per-PC frame maps. Per-PC safepoint maps remain
possible for future JIT or optimization work, but they are not part of the first
interpreter reclamation design.

## Safepoint Requests

Allocation pressure, ZCT growth, or explicit runtime requests do not force an
immediate stop at arbitrary program points. They set a pending safepoint request.
Attached threads continue until they reach one of the allowed safepoint checks,
publish their stack-scan record, and park or participate in reclamation there.
Multiple requests while a safepoint is already pending or in progress coalesce
into that safepoint.

This keeps allocation helpers and call-adaptation helpers from needing to make
their transient state scan-safe. Reclamation only runs after all attached threads
have arrived at allowed safepoints.

While a safepoint request is merely pending, attached threads may continue
executing, allocating, and mutating their stacks and ZCTs. Once a thread reaches
the safepoint slow path, publishes its scan record, and enters `GC`, it must stop
allocation and stack/ZCT mutation until the coordinator releases it.

The safepoint fast path is a hot-path poll embedded in committed call/return
paths: check the global pending-safepoint flag and continue immediately if it is
clear. This fast path must not set up a stack frame. When the flag is set, the
opcode handler tail-calls a cold helper that publishes the stack-scan record and
enters coordination/reclamation.

The first implementation can be single-threaded, but the API shape should leave
room for a global coordinator that iterates the registered `ThreadState`s tracked
by `VirtualMachine`.

Future multi-threading should use a
[CPython/PEP-703-style thread status model](https://peps.python.org/pep-0703/#thread-states):

- `Attached`: the thread may touch Python/Clover objects and mutate managed
  state. Attached threads must poll safepoints.
- `Detached`: the thread promises not to touch Python/Clover objects. It does
  not block safepoint coordination, but its published stack-scan record still
  participates in root scanning. Detached threads' stacks and ZCTs are scan-safe
  precisely because detached threads do not mutate them.
- `GC`: the thread is stopped or otherwise enrolled in the current safepoint
  reclamation cycle. Its scan record is stable.

Every registered thread has a stack-scan record. An idle record starts at the
Clover frame sentinel and publishes `Value::not_present()` as its accumulator.

A future native-extension API may support a CPython-like detach operation for
long-running native code. Detaching must leave behind a stable stack-scan record.
Native code may be running without an OS thread available to execute VM code on
request, so safepoint reclamation cannot rely on asking detached native code to
publish new state. Native transition handling will likely be responsible for
publishing the detached thread's stable scan record, but that boundary needs a
separate design pass.

[ThreadState::adopt_reclamation_state_from](../src/runtime/thread_state.cpp)
transfers a child's ZCT and tracked heap epoch to a parent. Any future thread
exit protocol must preserve pending candidates. The tracing build will need
to keep partially occupied stable slabs discoverable after thread exit.

## Safepoint And Reclamation Phases

The multi-thread coordination below describes a possible extension. The
current VM processes reclamation serially.

### 1. Request

The VM owns [SafepointRequests](../src/memory/safepoint_requests.h). The RC
allocator records `Collection` in an array of atomic action flags, then sets
the shared notification flag with a release store. A bare request sets only
the notification. Repeated requests for the same action coalesce.

The interpreter polls only the notification with a relaxed load. The single
mutator services its own requests synchronously. A multi-threaded coordinator
must synchronize with every requester before reading the actions and keep
them quiescent until clearing is complete.

### 2. Arrival

Attached threads poll the flag at allowed committed interpreter states.
When the flag is set, the slow path publishes the thread's frame pointer,
code object, resume PC, and accumulator state.

The multi-threaded design has the thread enter `GC` state and stop mutating
managed stacks, ZCTs, and heap ownership until reclamation is complete. The
current single-threaded implementation instead runs the per-arrival testing
callback with the active thread still installed, then enters
`ThreadState::NoActiveThreadScope` and calls
`VirtualMachine::complete_safepoint()`.

Detached threads do not need to execute an arrival slow path, but they must have
left behind a stable scan record at detach time. A detached thread with an
empty Clover stack can publish an idle record.

### 3. Quiescence

The coordinator waits until every registered thread is quiescent:

- attached threads have reached an allowed safepoint, published their scan
  record, and entered `GC`;
- detached threads already have stable scan records and do not need to run VM
  code to participate.

Only after this point may reclamation inspect all thread stack records and all
ZCTs.

Because all attached threads are in `GC` and detached threads promise not to
mutate VM state, the coordinator does not need per-ZCT locks while processing
ZCTs during the safepoint.

### 4. Root Collection

The coordinator walks each published frame chain and visits the published,
native and persistent root cells. `ReclamationRootSet` retains refcounted
object identities. It discards cell locations after reading them.

Root collection can be parallelized independently of VM thread count. Once
quiescence is reached, stack records are immutable scan tasks. There may be more
stack records than worker threads; workers can scan tasks from a queue, build
worker-local `absl::flat_hash_set<HeapObject *>` instances, and merge those sets
afterward. Detached threads are just scan records in this model; they do not
need to be available as workers.

### 5. Serial ZCT Processing

After root collection, the coordinator processes every registered thread's ZCT
serially. There is no common ZCT in the first design. Each thread ZCT is a vector
processed with the dynamic `scan < zct.size()` loop and scan/keep compaction.
Objects with positive refcount transition back to `Normal`. Zero-refcount objects
found in the global root set remain `InZct` and are compacted into that ZCT's
kept prefix. Zero-refcount objects not found in roots transition to
`Reclaiming`, are torn down, and eventually transition to `Dead`.

The coordinator also walks the valid-object bitmaps for slabs that were active
in each `ThreadLocalHeap` since the previous reclamation. For each young object
with `refcount == 0 && lifecycle_state == Normal`, the same root set acts as a
filter:

- if the root set contains the object, transition `Normal -> InZct` and append
  it to a ZCT so it remains discoverable after the current stack root
  disappears;
- otherwise transition it to `Reclaiming` and run the ordinary reclamation
  teardown path.

ZCT entries and slab-discovered young objects are two candidate sources feeding
one reclamation mechanism. They must not become separate collectors with
different liveness rules.

While a ZCT is being processed, ordinary static and dynamic span teardown uses
explicit reclamation scanning code rather than ordinary hot-path `decref()`
calls. The current implementation looks up the object's `NativeLayoutId`,
processes its release descriptor, clears each owned cell, and releases the
copied child value through the reclamation context. Child references that reach
zero append to the same ZCT currently being walked. This improves locality and,
more importantly, lets the dynamic scan process cascaded children in the same
safepoint sweep. If a cascaded child is stack-rooted, it is copied into the kept
prefix and remains in that ZCT for the next safepoint.

Layouts with `CustomRelease` descriptors are cold paths. Reclamation installs
the reclaimed thread as active before invoking the custom release callback, so
that callback may use ordinary `decref()` and still route cascaded zero-count
children to the correct thread's ZCT.

After ordinary or custom reference release, reclamation invokes the descriptor's
optional `destroy` callback before retiring the allocation. That callback only
destroys native state; owning containers must already have released their
managed references during the release phase.

ZCT processing should be serial in the first multi-thread-capable design. Unlike
root scanning, it mutates lifecycle state, compacts ZCTs, runs teardown, appends
cascaded zero-count children, clears slab valid-object bits, and records slabs
for release checks. These operations are too subtle to parallelize before the
basic invariants are proven.

A single heap object must appear in at most one ZCT across the VM.
Only `Normal -> InZct` enqueues. A cascaded child can enter the current
thread's queue regardless of where it was allocated. Debug builds check
uniqueness across tables before processing.

### 6. Slab Accounting And Reuse

When object teardown is complete, the object's valid bit is cleared in the
owning slab's valid-object bitmap, and that slab is remembered for a later
release check. `SlabAllocator::from_object` reads the
[backpointer at the mapping base](gc-heap.md#shared-slab-allocator). Slabs are
released only at explicit batch points after candidate processing and epoch-list
scanning are complete.

Teardown may process owned child fields word-by-word. For each owned field, it
should copy the child value, clear the field's ownership in the object, and then
release the copied child through the reclamation path that appends newly-zero
children to the currently walked ZCT. Two different fields may legitimately own
the same child and therefore release it twice; the lifecycle state still prevents
duplicate ZCT enqueue.

### 7. Release

After all ZCTs have been processed and slab accounting is complete, the
coordinator clears the actions, clears the notification, then releases
arrived threads. Previously attached threads resume from their safepoint
poll sites. Detached threads must reattach before touching Python/Clover
objects again.

The native machine stack is never scanned as managed storage. RC can protect
a native temporary through ownership or an explicit root cell. Tracing needs
a reachable edge or a registered root. Movement additionally requires every
surviving alias to be rewritten or reloaded.

Reclamation must not execute arbitrary Python finalizers. Initial teardown is
VM-native only: clear owned child references, `DECREF` children, and run only
destroy hooks that do not invoke Python code or allow Python-level resurrection.
Weakrefs, `__del__`, and C-extension `tp_dealloc` resurrection semantics require
a separate design.

The interpreter publishes its accumulator as `accumulator_or_not_present` at
a committed safepoint. Normal return publishes the return value in this cell.
Native publication clears the cell. When a native transition suspends an
operation with a live accumulator, the operation roots the cell it will reload.
