# Runtime reference map lookup by return PC

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Partial. The VM caches JIT reference maps by exact return PC. Static adapter lookup remains planned. |
| Scope | Shared executable range lookup, exact reference maps and cache lifecycle for static adapters and JIT code |
| Owning layers | The runtime owns map construction, lookup and the per-VM cache. Assembly supplies adapter labels. Each JIT code object owns its compiled maps. |
| Validated against | `4363c9a2` (2027-01-01) |
| Supersedes | N/A |

Given a return PC, the stack walker needs either a pointer to a complete
reference map or an answer that this PC has no registered map. A cache hit
should take one PC comparison. An empty bucket should rule out every PC
that hashes there, including native return addresses we have never seen.

## Two sources of maps

Put the map reader, executable range index and direct-mapped cache in
`src/runtime`. The walker uses the same lookup with or without
`CLOVERVM_ENABLE_JIT`. It supplies a normalized return PC and borrows the
result for the walk. The runtime needs no compiler session or JIT code
object to read a map.

| Source | Executable range | Map storage | Setup |
|---|---|---|---|
| Static adapters | Linked assembly between start and end symbols | Immutable runtime table built from linked labels | Once per VM before the first adapter call |
| JIT | Executable slab containing compiled versions | Immutable table owned by each `JitCodeObject` | Slab creation and `JitCodeObject` construction |

Build intrinsic and extension adapters alongside each port’s
[runtime assembly](../src/CMakeLists.txt#L478), including x86-64 and
AArch64 builds with the JIT disabled. They require no executable allocation.
Bind each map to the label immediately after its native call. A single return PC must
always describe the same writable roots. If two arities need different
layouts, give them distinct return sites. In particular, account for
extension handle cells that remain live across callbacks.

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

The [VM creates a code cache per thread](../src/runtime/virtual_machine.cpp#L760).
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

[VM code lookup](../src/runtime/virtual_machine.cpp#L681) resolves the
slab and then the live `JitCodeObject` containing the PC. This works even
for instructions without a reference map. Future exception lookup can
reuse that search and apply its own handler selection rules. Its fast
path stays separate because an empty reference map cache bucket says
nothing about exception coverage.

[Uncached map lookup](../src/runtime/virtual_machine.cpp#L688) searches
the object's table for the exact return PC without adjustment. It returns
a borrowed header even for a map with no roots. A missing object or map
returns `nullptr`. The stack walker must reject a miss at a known safepoint.

When static adapters are available, check their linked half-open range
before slab lookup and search their table directly for PCs in that range.
Static adapters require no slab index entries.

## The direct-mapped cache

**Stack walks only read the cache and indexes.** Multiple walkers can
share ordinary, non-atomic entries because the VM keeps the lookup data
stable until all walkers finish. The collector can still repair the root
slots described by the maps.

The [VM](../src/runtime/virtual_machine.h#L115) uses a
[`DirectMappedPcCache<uint32_t, 1024>`](../src/runtime/direct_mapped_pc_cache.h).
Each slot holds a machine PC and a borrowed pointer to the header, 16 bytes
on a 64-bit host. The array occupies 16 KiB per VM. Zero and all ones are
reserved PC keys.

The cache accepts a payload type and a power-of-two capacity of at least
two. It multiplies the full PC by `0x9e3779b97f4a7c15` modulo 2⁶⁴ and uses
the high log₂(capacity) bits as the index. The compiler derives the shift
from the capacity. With 1,024 entries the shift is 54.

| Cached PC | Map pointer | Meaning |
|---|---|---|
| Zero | Null | No registered PC hashes here |
| Valid PC | Header address | One representative of this bucket |
| All ones | Null | Tombstone. The bucket may still contain registered PCs |

The walker supplies a valid, normalized return PC. A match returns its
payload directly. An empty bucket returns `nullptr` without a range lookup.
A collision or tombstone takes the uncached path. Return its result
directly, leaving the bucket unchanged on both success and failure.

## Publication and destruction

**Every registered PC must hash to a bucket with a nonzero key.** Only
writers with exclusive access outside stack walks can change the cache.
The emitter must bind each mapped return PC to a continuation instruction
inside the encoded code range. This keeps cache hits consistent with slab
lookup. The constructor registers the object in its slab and
[publishes every entry](../src/runtime/virtual_machine.cpp#L694) before
the code can run. Future static adapters must publish their PCs
before the first call and keep the table alive while reachable.

During [JitCodeObject destruction](../src/jit/jit_code_object.cpp#L56),
the hook removes the object from its slab and calls
[`unpublish_reference_maps`](../src/runtime/virtual_machine.cpp#L701)
before freeing storage. The cache replaces each matching
`(pc, header address)` pair with a tombstone and leaves other pairs untouched.
Keep the indexes available through heap teardown,
following the [VM's code cache destruction order](../src/runtime/virtual_machine.h#L601).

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
is a separate decision. The map contains no owner pointer. Unpublish its entry
only once reclamation is permitted.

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
  previous object remains discoverable while live.
- [x] **Connect uncached JIT lookup.** Resolve compiled objects independently
  of map presence. [Tests](../tests/test_jit_code_object.cpp) cover exact
  hits, empty maps, unmapped instructions, native misses and reclamation.
- [x] **Add the direct-mapped cache.** [Cache tests](../tests/test_direct_mapped_pc_cache.cpp)
  cover fast misses, pair matching, collisions, tombstones and parallel
  readers. [VM tests](../tests/test_jit_code_object.cpp) compare cached and
  uncached JIT lookups and verify that collection removes dead entries.
- [ ] **Connect static adapter lookup.** Check the linked adapter range
  directly before slab lookup. Test linked continuation labels on both
  ports with the JIT off and no slabs. Verify adapter/JIT cache collisions.
- [ ] **Integrate static adapters under separate execution approval.**
  Verify argument and handle repair during forced collection in a nested
  callback, including stack arguments. Check exception conversion and
  native cleanup before unwinding. Exercise both ports without the JIT
  and mixed registration on JIT-enabled AArch64.
- [ ] **Verify the lookup boundary.** Run Debug checks and separate forced
  collection fixtures in Release. Measure hit, empty, collision and
  tombstone rates on mixed walks before tuning capacity or adding rebuilds.

The emitter continues to reject collecting instructions throughout these
steps. Enabling compiled calls and polls requires separate execution work.
A missing map at a known adapter or compiled safepoint is an invariant failure.
