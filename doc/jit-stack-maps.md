# Precise stack maps for compiled frames

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Not started |
| Scope | Writable roots at explicit compiled polls and in callers suspended at collecting calls |
| Owning layers | JIT lowering and allocation publication select roots. The backend binds maps to machine PCs. The runtime walks frames and repairs roots. |
| Validated against | `064e4b95` (2026-12-26), including the merged register allocator from [#322](https://github.com/runehol/clovervm/pull/322) |
| Supersedes | N/A |

A stack map answers one question. **Which writable cells must the collector
visit so that compiled execution resumes with relocated references?** At a
poll, those cells can be stack slots or saved registers. In a suspended
compiled caller, they are all stack slots.

[Side exits](jit-side-exit-lowering.md) reconstruct Python state. A stack
map needs no variable names, interpreter destinations or boxing recipes.
A tagged value used only by a later exit still needs repair if recovery will
read it. The [transition executor](jit-transition-program.md) continues to
run without safepoints.

## One rule for both kinds of stop

Use the allocator's [position numbering](jit-register-allocation.md#position-numbering)
and [minimum coverage](jit-register-allocation.md#minimum-coverage).
For each designated instruction let E be Early, L be Late and N be the next
Early position. After incoming transfers, select each assigned location for
which **one value interval** in the slice satisfies

```text
bundle.type == GPR64Tagged
and interval.start <= E
and interval.stop >= N
```

Intervals are half-open. An interval ending at N qualifies. Two touching
intervals in the same slice must stay separate. An argument in `x0` over
`[E,L)` and a result in `x0` over `[L,N)` can occupy the register continuously
without either value surviving the call. Testing the union of coverage would
incorrectly report a root.

| Stop | Instruction contract | Selected locations |
|---|---|---|
| Active poll | No operands, results, temporaries or allocator-visible clobbers | Tagged stack slots and GPRs |
| Suspended call | Arguments consumed Early, result defined Late, all allocatable registers unavailable across the call | Tagged stack slots only |

These contracts make full-instruction coverage sufficient. A Late use or
an Early definition can also occupy `[E,N)`. A collecting call must keep
such instruction-local requirements out of the tagged intervals sampled
by this rule. For example, put a pre-call guard and its recovery uses in a
separate instruction. Reject an unsupported shape during compilation.
A tagged register surviving a collecting call is an allocation error.

### A call followed by a poll

Suppose `a` is passed in `x0` and used again after the call. At E, a split
copies it to an eight-byte spill at `fp - 96`. At N the caller reloads it
into `x2`. The call returns a tagged result `b` in `x0`. Both are live at
the following poll.

| Location | Coverage at the call | Suspended map | Active map after the reload |
|---|---|---|---|
| `x0` | `a` until L, then `b` from L through the poll | — | `b` |
| `fp - 96` | `a [E,N)` | `a` | — |
| `x2` | Receives `a` at N | — | `a` |
| `fp - 104` | Unboxed double live across both stops | — | — |

The spill slice can have **zero occurrences**. Its incoming store and
outgoing reload establish its coverage. A collection inside the callee
repairs the spill, which the reload then reads. At the poll the old spill
is dead. If a later recovery path could still read it, the scan would have
to keep it live and the map would have to cover it too. Repair every live
copy, even when several cells hold the same reference.

## Constructing maps

1. **Lowering and scanning.** Identify polls and calls that may collect,
   including through callbacks or reentry. Number them with the same
   traversal used for allocation. Include all execution and recovery uses.
   Derive `GPR64Tagged` from the value representation. Untagged integers,
   doubles and native pointers are outside the root set. Raw movable heap
   pointers and derived addresses must not survive a stop. Recompute them
   from repaired base values when needed.
2. **Packing and assignment.** Equal allocation types are required for a
   merge and for both ends of an edge connection. Each slice inherits its
   bundle's type. `GPR64Raw` and `GPR64Tagged` share physical register choices,
   scratch registers and spill storage. A slot may hold different types
   at disjoint times. The allocator needs no GC-specific decisions.
3. **Publication.** Before discarding the completed assignment, intersect
   each tagged slice's [clipped coverage intervals](jit-register-allocation.md#clipping-bundle-coverage)
   with the ordered stop positions. Preserve gaps and definition boundaries.
   Record the locations alongside the occurrence assignments and transfer
   schedule, keyed by original instruction identity. Occurrences alone
   miss empty slices. Transfers alone miss unchanged locations.
4. **Materialization.** Finish the parallel moves for the boundary before
   observing the instruction. The [materializer](jit-register-allocation-materialization.md)
   may compose transfers and use scratch registers. No stop lies inside a
   transfer sequence. Scratch contents never enter the map.
5. **Emission and publication of code.** Bind each map to the actual
   machine continuation. Use the saved return PC for a suspended call
   and the slow-path return PC for an active poll. Resolve
   offsets relative to the code entry after [final layout and branch
   relaxation](jit-machine-code-emission.md). Keep immutable maps with the
   executing [JitCodeObject](../src/jit/jit_code_object.h) for as long as
   any activation can resume in it.

### Building logical maps during publication

In the [allocation driver](../src/jit/regalloc/allocator.cpp), build the
logical maps in `allocate_registers` after `assign_registers` succeeds and
before dropping `AssignedProblem`. At this point the original graph, packed
problem and complete assignment are all available.
Keep [`publish(problem, state)`](../src/jit/regalloc/publication.cpp)
usable by graph-free allocation fixtures. The proposed map builder sits
beside it and takes a list of stops explicitly.

1. Walk the unchanged MachineSSA graph with
   [`for_each_numbered_block`](../src/jit/regalloc/numbering.h). For each
   designated stop append its instruction ID, `positions.instruction(i)`
   and kind in position order. Include stops with no roots. Omit
   `TrustedHandlerCall` and `BoxF64`. They can issue machine calls but
   cannot collect. Skip map construction entirely for an empty list.
2. Walk the final partitions in
   [`AllocationState`](../src/jit/regalloc/allocation_state.h). For each
   tagged slice, obtain its assigned physical location once. Iterate
   [`slice.coverage.interval(bundle, index)`](../src/jit/regalloc/coverage.h)
   from `first_interval` through `last_interval` inclusive. Binary-search
   the first stop with E at or after the interval start and record the
   location while `next(E) <= interval.stop`. This visits empty slices
   without walking their occurrences. Never scan the envelope from the
   first start to the last stop across gaps.
3. Move the owned maps through [`RegisterAllocation`](../src/jit/regalloc/allocator.h)
   and [`RegisterAllocatedCFG`](../src/jit/emission_assignments.h) to the
   [backend](../src/jit/aarch64_backend.cpp). Stop instructions keep their
   IDs through materialization. Only the emitter turns these IDs into
   machine continuations. No runtime record borrows a graph, slice or
   compilation-session address.

For example, at E = 10 the required interval is `[10,12)`. A spill
received at 10 and passed on at 12 qualifies even with no intervening
occurrence. Two intervals `[8,11)` and `[11,14)` assigned to the same
register each fail the test. A useful independent check is to enumerate
stops first and compare the result with a simple scan of every clipped
interval, including the physically assigned location.

### Joins and backedges

Suppose a loop header expects tagged `p` in `x1` and unboxed `n` in `x2`.
The entry edge can bring them in reversed registers and swap through
scratch. A backedge can load `p` from a spill and leave `n` in `x2`.
After the transfers, both paths must establish every demanded live-in
value in its assigned location with the agreed type. Dead copies may
differ. A header poll needs one map and selects only `x1` for this pair.

A poll on an edge needs a distinct instruction at a defined boundary,
for example in a separate edge block. A stop halfway through a swap could
leave the only live reference in scratch. Supporting that would require
a different contract.

## Finding a map from a stopped frame

At a managed call, generated code stores the caller's tagged `CodeObject`
in the callee's [frame header](../src/bytecode/code_object.h#L505-L509).
The walker uses that owner to find the caller's compiled table and the
saved return PC to select an entry. The active poll publishes its own
owner. The compact encoding below is proposed.

Follow the bytecode exception table's division of work. The
[builder](../src/bytecode/code_object_builder.cpp#L1448-L1471) reserves an
entry by index and attaches relocations to jump targets. The
[code object](../src/bytecode/code_object.h#L704-L715) owns the finished
table and looks up a PC offset. A compiled table belongs to the particular
`JitCodeObject` whose machine code established the frame.

There is one important difference. [Exception dispatch](../src/runtime/interpreter.cpp#L628-L642)
subtracts one from a continuation offset to find a protected bytecode
range. A stack map describes **one exact continuation PC**. Use the saved
PC directly. A miss is a broken VM invariant, even if the preceding map is
empty or only one instruction away.

### Registering continuations

Publication supplies the roots and stop kind for each original instruction.
The emitter knows where that instruction actually suspends. For each
emitted stop it appends a pending entry to the appropriate table and
records the entry index and a continuation label. Use indices so growing
the builder's vectors cannot invalidate pending references.

- **Call.** Bind the label immediately after the instruction that sets the
  return address, before any reload or result move. On AArch64 this is the
  address written to `x30` by `bl` or `blr`. If an adapter subsequently
  calls native code, retain the original compiled continuation.
- **Poll.** Give each slow path a call to the shared save stub. Bind the
  label immediately after that call, before branching back to the fast
  path. The stub captures its incoming link before making another call.
  The shared stub's own runtime return PC cannot distinguish poll sites.
  Preserve the function's incoming return address separately, including
  in a function whose only machine call is the poll slow path.

Resolve the pending entries from the [emitter's final fragment starts](../src/jit/machine_code_emitter.h#L301-L333)
after relaxation. For example, a call starting at byte offset 64 can
encode as a four-byte `bl` or four address-building instructions and a
`blr`. The corresponding keys are byte offsets 68 and 84. Recording the
start plus four before relaxation would silently select the wrong PC.

Resolve each entry once, sort by final PC within each kind, and reject
duplicate PCs, unbound labels and invalid locations before making the
code callable. One IR instruction can have multiple machine continuations.
Each needs its own entry and must satisfy the same root contract or be
lowered into separate stops. Carry the completed table through
[code publication](../src/jit/jit_compiler.cpp) with the executable slice.
A failed compilation exposes neither an entry point nor a partial table.

### Compact AArch64 layout

Use one immutable byte vector owned by `JitCodeObject`. An empty vector
means the function has no stops. Otherwise encode the following fields
consecutively in native byte order, without inter-field padding. Read
potentially unaligned integers with fixed-size copies. The table contains
no heap references.

| Field | Encoding |
|---|---|
| Call count C, poll count P | Two `uint32_t` values |
| Bitmap width B | `uint32_t`, in bytes per stop |
| Call keys | C sorted instruction offsets |
| Poll keys | P sorted instruction offsets |
| Stack bitmaps | C call rows followed by P poll rows, B bytes apiece |
| Tagged GPR masks | P `uint32_t` masks, one per poll in poll-key order |

Store each key as the byte displacement from the executable entry divided
by four. Use two bytes per key when the encoded code size is at most
256 KiB and four bytes otherwise. Require a four-byte-aligned continuation
strictly inside the encoded code, so the largest small key is 65535.
The code object already records the encoded size. Padding in the code
allocation never extends the valid range.

For the [current AArch64 frame](jit-register-allocation.md#managed-jit-frame),
bit zero always names `fp[-1]`. The first spill starts at byte displacement
−8 and the [entry constraints](../src/jit/aarch64_allocation_constraints.cpp)
put all supported arguments in registers. Parameter slots read by an
interpreter entry thunk are no longer authoritative once those arguments
have been loaded. They do not shift the bitmap origin. For a negative
spill byte displacement d, compute `i = (-int64_t(d) / 8) - 1` after
checking alignment. Widen before negating. Check i against the compiled
spill extent in cells. A future ABI with live stack-passed arguments
must specify how to cover those cells before enabling such calls.

Bit i is bit `i % 8` of byte `i / 8`, least significant bit first, and
selects `fp[-1 - i]` using a signed cell index. Holes, padding and unused
high bits in the last byte are zero. The walker visits structural roots
separately.

At construction, find the largest selected bit index D across both tables.
Store `B = floor(D / 8) + 1`, or zero if there are no stack roots. Every
row has that width. The scanner reads B directly without computing the
frame size or inspecting other rows. Validate whole-cell alignment, slot
ownership, frame bounds, allowed GPRs and size arithmetic at construction.

For polls, bit r names the saved cell for architectural register `xr`.
This mask selects tagged cells from the stub's save image. The stub also
preserves live untagged registers. A call row has no register field and
the builder rejects any nonzero call mask.

For key width K the payload costs `12 + (C + P) * (K + B) + 4 * P` bytes.
For example, with two-byte keys and two-byte bitmaps, 20 calls and two
polls take 108 bytes, excluding the vector object and allocator
overhead. Storing a mask for every stop would add 80 bytes. A single
wide, sparse frame can make B expensive. Measure the distribution of
bitmap widths before adding compression or a second encoding.

### Walking the table

The walker already knows the stop kind. Only a thread stopped in the
poll stub uses the poll table. A compiled frame suspended below another
frame, including a collecting native transition, uses the call table even
when it is the youngest compiled frame.

1. Obtain the frame's FP, executing code owner and continuation. The poll
   stub must publish the owner explicitly. The backend may load it from
   a tagged pool entry on the slow path. `x24` can hold an allocated
   value in compiled code, so capture live registers before repurposing it.
   For an older caller, use the younger frame's saved caller code object,
   previous FP and compiled return PC, or the adapter's equivalent record.
   The interpreted return PC is a separate field.
2. Compute the checked displacement from the executing entry, validate
   range and alignment, and binary-search the chosen key array for an
   exact match. A call at index j uses stack row j. A poll at index j
   uses stack row C + j and mask j. Even a stop with no roots has a key.
3. Visit each set bit as a writable tagged cell. For a poll, visit the
   selected saved registers as well. Resume from the repaired storage.
   Lookup and scanning allocate no memory and invoke no managed code.

In the earlier example, the cell 96 bytes below FP is `fp[-12]`, bit 11. With
no deeper root in any map, B is 2. The call row is `00 08`. The poll row
is `00 00` with register mask `0x00000005` for `x0` and `x2`. The unboxed
double at `fp[-13]` leaves bit 12 clear.

This lookup relies on [single publication](../src/bytecode/code_object.cpp#L162-L167)
and the [strong reference to compiled code](../src/bytecode/code_object_strong_slots.h#L51)
from the rooted bytecode owner. It requires no global PC registry. Before
allowing replacement or multiple versions, retain the exact executing
version for each activation or provide a version-aware PC index. Searching
the latest version's table would be unsafe.

## Running and resuming

**Active poll.** Emit a dedicated `SafepointPoll` with an observable effect
so dead-code elimination retains it. Initially place polls at the loop
polling sites, including the fall-through path of conditional loop jumps.
Scheduling may move a poll within its basic block while respecting effect
ordering and GC safety. Build its map at the final position. When no
request is pending, continue in compiled code. On the slow path the stub
saves live registers in a known writable layout before entering the runtime. The
collector visits the selected saved GPR cells. Restore all live registers,
including untagged values, from the saved image before resuming.

**Suspended caller.** Managed calls preserve no allocator-visible registers.
The caller keeps surviving values in its own managed frame. A callee or
adapter must take responsibility for incoming references before collection
is possible. A consumed argument can disappear from the caller's map.
A separate copy needed after return remains the caller's responsibility.
Fixed VM context follows the [calling convention](aarch64-jit-calling-convention.md).

**Native calls.** Proven non-safepointing helpers can use the platform ABI
directly. A potentially collecting native transition publishes the suspended
managed state and follows the [native rooting contract](native-rooting-policies.md).
The walker skips opaque native frames through transition links. No older
compiled root depends on finding a native callee's register save.

**Mixed frames.** Start with the published execution mode. Distinguished
adapter return addresses tell the walker when to switch between compiled
maps and the [interpreter scanner](../src/memory/managed_frame_roots.h).
A side exit into the interpreter above a compiled caller must retain a
recognizable boundary and the caller's original compiled continuation.
Adapter layout and insertion are separate transition work. Keep structural
roots such as the owning code object covered by the frame or publication
contract independently of allocator-managed values.

## Implementation boundary and checks

### First implementation proposal

Start with one active compiled frame entered from the interpreter. The
[existing visibility invariant](jit-register-allocation.md#frame-visibility-at-safepoints)
keeps raw spills invisible to GC until the frame returns or completes
recovery. A continuing poll changes that invariant. The first executable
test should collect inside a compiled loop and continue in the same
activation with a relocated object. Compiled Python calls and their
adapters can follow separately.

1. **Check publication without executing a poll.** Extend the
   [publication fixtures](../tests/test_jit_allocation_publication.cpp)
   with explicit stop positions, then exercise table encoding and lookup.
   Keep the check for forbidden register roots at a suspended call even
   before managed call lowering exists.
2. **Bind real PCs.** Insert `SafepointPoll` in the
   [translator](../src/jit/core_bytecode_translator.cpp) at `LoopJump`,
   `LoopJumpIfTrue` and `LoopJumpIfFalse`, before guard or branch lowering.
   Keep it through Core optimization and MachineSSA lowering. Loop depth
   alone cannot identify these sites. Include its slow call in
   [link-register preservation](../src/jit/aarch64_link_register_preservation.cpp).
   The allocator sees a preserving instruction. The backend sees a call
   that overwrites the link register. Resolve labels after relaxation in
   [finalization](../src/jit/machine_code_emitter.h) and hand the checked
   table to `JitCodeObject` with the code. Keep executable polling disabled
   until the runtime can scan and resume the frame.
3. **Publish a compiled stop.** Give
   [`PublishedFrameState`](../src/runtime/thread_state.h) an explicit
   compiled alternative with managed FP, rooted owner, machine continuation
   and a borrowed writable save image. The current
   [publication path](../src/runtime/thread_state.cpp) validates bytecode
   PCs and derives the frame low address from interpreter slots. A compiled
   stop uses its own PC validation and compiled spill extent. Retain the
   [entry capacity check](../src/jit/aarch64_jit_entry.h) for the larger
   of spill and recovery space. Keep the save image stable until the
   runtime withdraws the record, before restoring registers or releasing
   the stub frame. A nested entry must preserve the outer publication.
4. **Walk and resume.** The [frame visitor](../src/memory/managed_frame_roots.h)
   scans only mapped spills and saved GPR cells in the compiled activation.
   Pass their actual addresses as [`HeapReferenceSlot`](../src/memory/heap_reference_slot.h)
   views. Never run the interpreter locals or continuation scan over raw
   spills. Visit the caller code cell at FP + 16 exactly once as a
   structural root, even if allocation also names that tagged location.
   Exclude that exact cell from the bitmap. A separately live copy in a
   spill or register still needs its own entry. Follow the repaired caller
   code cell and previous FP into the interpreter walk. A standalone test
   frame outside the thread's managed stack requires its own valid
   publication protocol before it may execute a collecting poll.

Use a distinct poll save image from the side-exit scratch buffer. Save all
allocator-visible GPRs and the live SIMD widths before runtime work, using
reserved scratch registers for the request test and stub dispatch. A poll
has no result to replace the interpreter accumulator. In particular,
`x20` and `x24` may both contain ordinary allocated values. Restore them
from the repaired image. The slow path must service the VM's pending
request without converting the machine PC to a bytecode offset.

Exercise a conditional loop with a request raised **after** compiled
entry, since a pending request at entry selects the interpreter. Make
both the taken and fall-through cases consume relocated values. Check
that a subsequent side exit reconstructs those values, and that the
thread no longer publishes the stub's save image after resumption. A
test that only checks the final Python result can pass by falling back
to the interpreter without ever exercising a compiled stop.

The [roadmap](jit-near-term-roadmap.md) describes recovery to the
interpreter on a pending loop poll. That remains a different execution
path from direct compiled resumption. Pruning dead temporaries from
snapshots remains separate work.

### Verification

The central verification property is that relocating the selected cells
and then executing transfers, reloads or recovery yields the relocated
value at every later managed read and preserves every live untagged value.
The allocator's value-flow proof provides a starting point. Establishing
this property also requires faithful scanning, instruction timing, PC
binding and runtime repair.

- Check empty slices, touching definitions, repeated arguments, recovery-only
  uses and reuse of a spill by tagged and unboxed values at different stops.
- Exercise both incoming edges of a join, a swap and a loop backedge.
  Confirm that a dead stale copy is never read.
- Force relocation with an active poll above suspended callers and across
  native reentry. Check normal return, exceptional return and a later side
  exit. Exercise both short and expanded call encodings and an empty map.
- Round-trip call-only, poll-only and mixed tables. Check zero-width rows,
  odd and even register argument counts with the same bitmap origin,
  bitmap byte boundaries, both key widths and a PC that
  falls between keys. Verify that two polls sharing one stub select their
  own maps. Reject an invalid call mask before publication.
