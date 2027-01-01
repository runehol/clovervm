# Runtime reference map lookup by return PC

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | The collector scans extension and compiled frames using exact return PCs. Intrinsics have no maps. |
| Scope | Shared executable range lookup, exact reference maps and cache lifecycle for static adapters and JIT code |
| Owning layers | The runtime owns map construction, lookup and the per-VM cache. Assembly supplies adapter labels. Each JIT code object owns its compiled maps. |
| Validated against | macOS ARM64 Debug, JIT Release and focused Release tests, plus x86-64 Release adapter tests under Rosetta at `d4f1feb3` |
| Supersedes | N/A |

Given a return PC, the stack walker needs the exact reference map and
any compiled object it must keep alive. A cache hit
should take one PC comparison. An empty bucket should rule out every PC
that hashes there, including native return addresses we have never seen.

## Two sources of maps

The map reader, executable range index and direct-mapped cache live in
`src/runtime`. The walker uses the same lookup with or without
`CLOVERVM_ENABLE_JIT`. It supplies a normalized return PC and borrows the
result for the walk. The runtime needs no compiler session or JIT code
object to read a map.

| Source | Executable range | Map storage | Setup |
|---|---|---|---|
| Extension adapters | Linked assembly between start and end symbols | Immutable runtime table built from linked labels | Once per VM before the first adapter call |
| JIT | Executable slab containing compiled versions | Immutable table owned by each `JitCodeObject` | Slab creation and `JitCodeObject` construction |

Intrinsic and extension adapters build alongside each port’s
[runtime assembly](../src/CMakeLists.txt#L478), including x86-64 and
AArch64 builds with the JIT disabled. They require no executable allocation.
Intrinsic adapters never read arguments after the native call. They have
no reference maps. Intrinsics root any values they need across a safepoint
and reload them from those roots. Compiled callers still map their own
live values at the managed call.

The VM [builds extension maps](../src/runtime/virtual_machine.cpp#L545)
for arities zero through seven. Each map selects the eight handle cells
and the arguments at the exact return label after the native call.
Interpreter entries use the bound argument vector on both ports. AArch64
JIT entries spill register arguments below the handle cells and have
their own return labels. See [handle storage](indirect-native-handles.md#managed-frame-storage).

## Shared map format

Keep the [existing root selection and exact continuation PCs](jit-reference-maps.md).
Reuse the [shared table format](jit-reference-maps.md#entry-format) for both
sources. The header sits next to its payload.

| Storage per table | Representation |
|---|---|
| Sorted index | Absolute return PC and a borrowed pointer to the record header |
| Map array | Consecutive variable-length records in immutable `uint32_t` storage |

Given the header address alone, the walker can construct a borrowed
`ReferenceMapView` without searching, allocating or copying. Even a
safepoint with no roots has a header and a valid address.

Use the same absolute PC for lookup, `publish` and `unpublish`.
Static entries use the linked addresses of continuation labels.
Validate lengths and unique keys when constructing each table.
The shared [builder](../src/runtime/reference_map_table.cpp) resolves temporary
word offsets to pointers after copying the records into a fixed array.
Keep emission and compilation errors in the JIT.

## Shared executable range lookup

Use the same [range index](../src/runtime/machine_address_range_index.h)
at both levels. Insertion takes an object by reference and stores its
address. The owner keeps the object at that address until removal.
Lookup returns the borrowed pointer on a hit and `nullptr` on a miss.

Each instance stores disjoint half-open ranges in a vector sorted by
start address. Reject empty or overlapping ranges on insertion. Binary
search for the last start at or below the PC and check the exclusive end
to reject gaps.

| Index owner | Range | Result |
|---|---|---|
| `VirtualMachine` | Full executable address span of a JIT slab | Borrowed `CodeCacheSlab *` |
| `CodeCacheSlab` | `[start, start + encoded_code_size)` | Borrowed `const JitCodeObject *` |

The [VM creates a code cache per thread](../src/runtime/virtual_machine.cpp#L857).
Each regular thread cache registers the full slab once at its executable
address and removes it at destruction. Separate writable aliases and the
private AArch64 helper cache stay outside the index. A constant pool,
padding or unused capacity can resolve to a slab. The
[per-slab index](../src/jit/code_cache_slab.h) returns no object there.

[Construction](../src/jit/jit_code_object.cpp#L50) registers the encoded
instruction range after executable publication and before installation on
a `CodeObject`. The slab borrows stable pointers without tracing them.
Construction and native destruction both find the slab through the owning
VM using the entry PC. The object stores neither pointer.

[VM code lookup](../src/runtime/virtual_machine.cpp#L754) resolves the
slab and then the live `JitCodeObject` containing the PC. This works even
for instructions without a reference map. Future exception lookup can
reuse that search and apply its own handler selection rules. Its fast
path stays separate because an empty reference map cache bucket says
nothing about exception coverage.

[Uncached map lookup](../src/runtime/virtual_machine.cpp#L773) searches
the static table or the compiled object’s table for the exact return PC. Cached and
uncached lookups return the same [`ReferenceMapLookup`](../src/runtime/virtual_machine.h#L69)
by value. Both pointers are borrowed.

| Result | `map` | `owner` |
|---|---|---|
| No exact map, including an unmapped instruction inside JIT code | Null | Null |
| Compiled continuation, including a map with zero roots | Header | Exact `JitCodeObject` |
| Intrinsic adapter continuation | Null | Null |
| Extension adapter continuation | Header | Null |

On a miss the walker continues without a second lookup to classify the
frame. A collecting site needs a map for any live adapter slots or compiled owner.
On a hit the [walker](../src/memory/managed_frame_roots.h) visits the
owner if present and scans the map even when the owner is null. The
cache itself keeps no object alive.

The slow path checks the linked half-open adapter range before slab lookup
and searches its table directly for PCs in that range.
Static adapters require no slab index entries.

## The direct-mapped cache

**Stack walks only read the cache and indexes.** Multiple walkers can
share ordinary, non-atomic entries because the VM keeps the lookup data
stable until all walkers finish. The collector can still repair the root
slots described by the maps.

The [VM](../src/runtime/virtual_machine.h#L124) uses a
[`DirectMappedPcCache<ReferenceMapLookup, 1024>`](../src/runtime/direct_mapped_pc_cache.h).
Each slot holds the PC, map header pointer and owner pointer. That costs
24 bytes per slot and 24 KiB per VM on a 64-bit host. The sorted per-object
table still uses 16 bytes per entry. Only the key determines occupancy,
so the generic cache can also store a null pointer as a valid payload.

The cache accepts a trivially copyable payload type and a power-of-two capacity of at least
two. It multiplies the full PC by `0x9e3779b97f4a7c15` modulo 2⁶⁴ and uses
the high log₂(capacity) bits as the index. The compiler derives the shift
from the capacity. With 1,024 entries the shift is 54.

| Cached PC | Payload | Meaning |
|---|---|---|
| Zero | `T{}` | No registered PC hashes here |
| Valid PC | Published value | One representative of this bucket |
| All ones | `T{}` | Tombstone. The bucket may still contain registered PCs |

The walker supplies a valid, normalized return PC. A match returns its
payload directly. An empty bucket returns `T{}` without a range lookup.
A collision or tombstone takes the uncached path. Return its result
directly, leaving the bucket unchanged on both success and failure.

## Publication and destruction

**Every registered PC must hash to a bucket with a nonzero key.** Only
writers with exclusive access outside stack walks can change the cache.
The emitter must bind each mapped return PC to a continuation instruction
inside the encoded code range. This keeps cache hits consistent with slab
lookup. The constructor registers the object in its slab and
[publishes every entry](../src/runtime/virtual_machine.cpp#L786) before
the code can run. The [VM constructor](../src/runtime/virtual_machine.cpp#L623)
publishes extension maps with a null owner. The VM keeps the table alive
until after cache destruction.

During [JitCodeObject destruction](../src/jit/jit_code_object.cpp#L56),
the hook removes the object from its slab and calls
[`unpublish_reference_maps`](../src/runtime/virtual_machine.cpp#L794)
before freeing storage. The cache replaces each matching
`(pc, header address, owner)` triple with a tombstone and leaves other
entries untouched.
Keep the indexes available through heap teardown,
following the [VM's code cache destruction order](../src/runtime/virtual_machine.h#L634).

For example, compiled calls A and B hash to the same bucket. Publishing B
displaces A. Looking up A finds its map through the slab and leaves B
cached. Destroying B leaves a tombstone. Repeated lookups of A still find
its map and leave the tombstone intact. Writing zero would hide A.

A frequently visited PC can therefore pay the slow lookup cost on every
walk. Measure repeated collisions and tombstone hits before tuning the
capacity and hash. Defer explicit rebuilds until measurements justify them.

## Implementation plan

This is the lookup work in [stage 4](single-stack-implementation-plan.md#4-enable-compiled-safepoints-and-direct-calls).
[Executing code lifetime](single-stack-interpreter.md#lifetime-of-compiled-code)
is a separate decision. The cached owner pointer is weak. Unpublish the
object's maps only once reclamation is permitted.

- [x] **Pack the JIT maps in place.** Preserve absolute return PCs, validate
  representability and test standalone decoding, empty, register-only,
  multiword and mixed maps, sorting, duplicates and overflow.
- [x] **Move the table, builder and reader to the runtime.** Keep AArch64
  location conversion in the JIT. Split
  [portable table tests](../tests/test_reference_map_table.cpp) from
  [AArch64 binding tests](../tests/test_jit_reference_map_table.cpp).
- [x] **Build the shared range index and its VM instance.** Register
  slabs from multiple thread caches. Tests cover
  [range boundaries and overlap](../tests/test_machine_address_range_index.cpp)
  and [aliases, teardown and VM isolation](../tests/test_code_cache.cpp).
- [x] **Reuse the index in each slab.** Register each `JitCodeObject` and
  remove it on destruction. Tests cover [encoded bounds and collection
  in either order](../tests/test_jit_code_object.cpp) and
  [failed publication](../tests/test_code_cache.cpp).
- [ ] When `CodeObject` supports replacing installed code, verify that the
  previous object remains discoverable while live. The test-only replacement
  in [SuspendedCallerKeepsReplacedVersionAlive](../tests/test_aarch64_execution.cpp)
  verifies lookup through the suspended caller and reclamation after return.
  Production publication remains one-shot.
- [x] **Connect uncached JIT lookup.** Resolve compiled objects independently
  of map presence. [Tests](../tests/test_jit_code_object.cpp) cover exact
  hits, empty maps, unmapped instructions, native misses and reclamation.
- [x] **Add the direct-mapped cache.** [Cache tests](../tests/test_direct_mapped_pc_cache.cpp)
  cover fast misses, payload matching, collisions, tombstones and parallel
  readers. [VM tests](../tests/test_jit_code_object.cpp) compare cached and
  uncached maps and owners, exercise a null owner on a cache hit and verify
  that collection removes dead entries.
- [x] **Connect static adapter lookup.** The linked range precedes slab
  lookup. [Map tests](../tests/test_jit_code_object.cpp) check every
  extension return label without a slab and exercise a cache collision
  followed by JIT code reclamation.
- [x] **Integrate static adapters.** [Interpreter tests](../tests/test_interpreter.cpp)
  exercise wide calls, native cleanup and exception conversion on both
  ports. [Native module tests](../tests/test_native_module_build.cpp)
  check handle repair across re-entry. [Compiled calls](../tests/test_aarch64_execution.cpp)
  exercise AArch64 register arguments through collection and exceptions.
- [x] **Verify the lookup boundary.** Run Debug checks and separate forced
  collection fixtures in Release.
- [ ] Measure hit, empty, collision and tombstone rates on mixed walks
  before tuning capacity or adding rebuilds.

AArch64 emits maps for [polls](jit-reference-maps.md#executable-integration)
and [managed calls](jit-reference-maps.md#managed-call-continuations).
Compiled callers reach native adapters through managed calls. Emission
of `NativeCallWithRefMap` remains separate work. A missing map at a known
extension call or compiled safepoint is an invariant failure.
