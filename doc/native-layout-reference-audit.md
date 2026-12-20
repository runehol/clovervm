# Native Layout Reference Audit

| Field | Value |
|---|---|
| Document type | Investigation (architecture audit) |
| Status | Accepted |
| Implementation | Full moving collection is the default. Four registered layouts remain stable. |
| Scope | Managed-reference ownership, weak fields, and native storage for every registered native layout |
| Owning layers | Runtime layouts supply cells. Memory management supplies liveness and forwarding decisions. |
| Validated against | Stage 6 audit at `23374973` plus the `Bytes` descriptor test (2026-12-13) |
| Supersedes | N/A |

This inventory follows `CL_NATIVE_LAYOUT_REGISTRY` in
[`native_layout_registry.h`](../src/memory/native_layout_registry.h). It is a
field and ownership audit. The layout registry records production mobility.
The [implementation notes](generational-copying-gc-implementation.md) describe
rooting, collection and generational barriers.

Every `Object`/`InlineSlotObject` subtype inherits strong shape and overflow
storage cells. The table lists its additional cells. Typed SMI/bool count cells
may be included in ordinary spans but are immediates, not heap edges. An array
wrapper owns its backing handle; the backing exposes its own elements, so the
owner scanner must not recursively enumerate them.

## Registered Layout Inventory

| Registered C++ layout | Additional strong cells / reference storage | Weak or native-only state |
|---|---|---|
| `BigInt` | No additional edges | Digit count, sign and trailing digits are scalar storage, not pointers; temporary BigInt views/scratch are not this heap layout |
| `ByteArray` | Raw-array backing handle | Byte contents and borrow spans are not heap edges |
| `ByteArrayIterator` | Optional source bytearray | Index is SMI |
| `Bytes` | No additional edges | Count is SMI; byte payload is native data |
| `BytesIterator` | Optional source bytes | Index is SMI |
| `List` | Value-array backing handle | Sort mutation flag is scalar |
| `Tuple` | Trailing initialized values, SMI-counted span | Size is SMI |
| `EnumerateIterator` | Source iterator and next index (which may be BigInt) | None |
| `ZipIterator` | Sources tuple | Strict flag is inline bool |
| `RangeIterator` | No additional heap edges | Current/stop/step are SMI cells |
| `StringIterator` | Source string | Index is SMI |
| `TupleIterator` | Source tuple | Index and length are SMI |
| `ListIterator` | Source list | Index is SMI |
| `DictKeysView` | Dict | Stack iterator helpers are not persistent heap fields |
| `DictValuesView` | Dict | As above |
| `DictItemsView` | Dict | As above |
| `DictKeyIterator` | Optional dict | Index, expected size and remaining count are SMI |
| `DictValueIterator` | Optional dict | As above |
| `DictItemIterator` | Optional dict | As above |
| `ModuleObject` | All inline attribute cells, current globals/builtins validity cells, dependent-cell array backing | The backing holds consumer cells weakly. Transient `ModuleBuiltinsLookup` is not a heap field |
| `ModuleLoaderObject` | Kind, name, path | None |
| `ModuleSpecObject` | Name, loader, origin, search locations, has-location, parent | Inline values remain in the span |
| `ExceptionObject` | Args tuple | No Python finalizer is introduced by this audit |
| `StopIterationObject` | Inherited args plus value | None |
| `OSErrorObject` | Inherited args plus errno, strerror, filename, filename2, characters-written | Inline/sentinel values remain in the span |
| `Float` | No additional edges | Double payload is native data. NaNs use a canonical address-independent hash. |
| `Cell` | Current value | An empty cell holds the `not_present` sentinel |
| `Function` | Code object, name, qualified name, module, optional defaults tuple, docstring and closure tuple | The closure tuple owns its cells. Copied call-signature metadata is scalar. |
| `Dict` | One `DictBacking` handle | Bucket offset is relative to the movable backing |
| `DictBacking` | Three cells per initialized entry | Raw buckets follow entry capacity and are copied without tracing |
| `SlotDict` | Target object | Iterator helpers are transient, not heap fields |
| `IOBaseObject` | No additional heap edges | Base-closed flag is bool |
| `BufferedIOBaseObject` | Inherited IOBase cells only | No additional native resource state |
| `RawIOBaseObject` | Inherited IOBase cells only | As above |
| `FileIOObject` | Name and mode, inherited base cells | Closed/closefd are bool; fd/access/seekability are native scalars. Existing explicit-close-only policy is unchanged; no resource finalizer is added |
| `Slice` | Start, stop, step | None |
| `Property` | Getter, setter, deleter and docstring value | The `doc_from_getter` flag is an immediate bool in the span |
| `BoundMethod` | Callable and receiver | None |
| `StaticMethod` | Wrapped value | None |
| `ClassMethod` | Wrapped value | None |
| `String` | No additional heap edges | Count is SMI; characters are not pointers |
| `Instance` | Initialized inline prefix, property-counted | Shape supplies capacity for sizing, not the initialized reference bound; uninitialized tail is not scanned |
| `CodeObject` | Defining module, local scope, name, lexical qualified name, docstring, JIT code, keyword-remap backing handles, native constant-table entries and owned expanded-call plan names, in addition to shape and overflow | Tracing also visits the active cache fields listed below. The compilation-unit pointer, bytecode, source offsets, exception tables, native targets and trusted resolver are native metadata. |
| `jit::JitCodeObject` | Tagged constant-pool prefix, even though externally stored | Untagged pool suffix, code slice, executable addresses and frame metadata are not managed edges |
| `ValidityCell` | No references | Valid bit and dependency-mutability enum only. A populated cache retains its cell even after invalidation. |
| `Scope` | Parent scope, raw name-table/index backing handles, value-array name backing handle | Raw index-table elements are not references |
| `Shape` | Class, all descriptor names including latent ones, transition names and all targets including inverse deletes in native vector storage | Descriptor location and flag records are scalar. |
| `OverflowSlots` | Property-counted full capacity of initialized cells | Logical size is not the scan bound; unused capacity is initialized to `not_present` |
| `RawArrayBacking` | No references | Opaque byte payload; `storage_bytes` records its storage extent |
| `ValueArrayBacking` | Recorded Value-cell extent | Cells include compound entry records |
| `WeakValidityCellArrayBacking` | No strong elements | One weak unit for the active prefix |
| `HandleChunk` | All initialized handle cells | Native extension context/frontier pointers are roots/borrow state outside the chunk, not chunk fields |
| `WeakReference` | No additional strong edges | `target_` is one nullable weak unit. The cached hash and presence flag are scalar. |
| `RandomEngine` | No additional edges | MT19937 state words and index are native data |
| `ClassObject` | Name, bases, MRO, inline attrs, two current validity cells, attached-cell array backing, instance root shape and constructor thunk | The backing holds its validity cells weakly. The class owns the cached constructor thunk. |

`Invalid` and `TestOnly` IDs are deliberately not production registry entries.

[WeakReference](../src/builtin_types/weak_reference.cpp) is movable. The
destination object publishes its own target field for repair. Construction
sets it once, and only the collector can subsequently forward or clear it.
The referent has no reverse link. A [full VM test](../tests/test_weakref.cpp)
checks forwarding and liveness of both objects. [Python lifetime tests](../tests/python/test_weakref.py)
exercise last-root removal, cycles, re-entry and repeated collections.

## CodeObject Cache Fields

The [cache field visitor](../src/bytecode/inline_cache_slots.h) selects
the active managed fields for tracing. The
[strong scanning](../src/bytecode/code_object_strong_slots.h) visits these
writable slots on each reachable code object. Code objects emit no weak
cache units. Expanded-call keyword names are scanned once as owned fields.

| Cache family | Managed components scanned strongly under tracing |
|---|---|
| Attribute read | Receiver shape and lookup validity cell. `ConstantValue` adds the cached value, and `ReceiverSlot` adds the storage owner. `BindFunctionReceiver` and the descriptor reads (`DataDescriptorGet`, `NonDataDescriptorGet`, `StaticMethodGet`, `ExactPropertyGet`) add both the storage owner and the cached value or getter in `constant_or_getter`. |
| Attribute mutation | Receiver shape and lookup validity cell. `StoreExisting` adds the storage owner. `AddOwnProperty` and `DeleteOwnProperty` add the next shape. `DescriptorSet`, `DescriptorDelete` and `ExactPropertySet` add the descriptor and its hook. `ChangeClass` uses only the common fields. |
| Module-global read | Validity cell and slot storage owner |
| Module-global mutation | Validity cell and existing-slot storage owner |
| Ordinary function call | Guard identity (exact callable or receiver shape), optional guard validity cell, function and code object |
| Keyword call | Same fields as an ordinary function call. The destination-register array is native data. |
| Expanded call | Guard identity, optional guard validity cell and function. The binding plan owns its keyword names strongly. |
| Operator | Pointer-valued shape keys, optional operand lookup cells, function and code object. The trusted handler is a native function pointer. |

### Weak repair

The [tracing collector](../src/gc/tracing_collector.h) attempts repair while draining
strong work. Targets outside the collection, forwarded movable targets and
marked stationary targets resolve immediately. An unresolved target remains
unchanged, and the driver queues its exact repair unit for a late pass. After
strong closure, the late pass reports unresolved selected targets as dead.
`WeakReference` clears its target when the resolver reports it dead.
A [validity-cell backing](../src/object_model/weak_validity_cell_array.cpp)
compacts resolved valid guards into its active prefix. The owner must stay
valid through repair. Active managed cache fields
participate in strong closure and never enter this weak repair queue.
See the [descriptor contract](native-layout-descriptors.md).

## Stage 6 live tracing audit

[VirtualMachine::trace_roots](../src/runtime/virtual_machine.cpp) feeds each
thread's four inventories to the same collector, then adds VM slots and
canonical builtin classes. The test observer runs after strong closure and
weak repair, before sweep. This lets tests inspect unreachable objects while
their storage is still valid.

| Source | Evidence |
|---|---|
| Published code and accumulator, managed frames | [Publication tests](../tests/test_published_roots.cpp) rewrite aliases and skip padding. [Native initializer tests](../tests/test_native_module_build.cpp) check suspended handles and interpreter values alongside an unreachable cycle. |
| Native stack and counted registrations | [Root tests](../tests/test_root.cpp) check duplicate registrations, rewrites and loss of marks after removal. [JIT tests](../tests/test_jit_code_object.cpp) keep unpublished code and its tagged constants alive through a stack heap root. Pure views add no roots. |
| Thread state | [Persistent root tests](../tests/test_persistent_roots.cpp) check the layout class array, five shapes and both pending exception representations. |
| VM state | [VM tests](../tests/test_vm_persistent_roots.cpp) cover cached classes, shapes, adapters, helpers, dispatch names and module reachability. [Canonical class tests](../tests/test_builtin_class_roots.cpp) remove a public binding and check the class and MRO. |

[Interned strings](../src/runtime/virtual_machine.h) are allocated immortal.
[CompilationUnit](../src/compiler/compilation_unit.h) stores native source
and filename strings. Neither requires an extra collectible root for that
storage. Stage 4 still owns the audit of native temporaries across re-entry.

All 54 registry entries have an inventory row. The
[descriptor tests](../tests/test_native_layout_descriptor.cpp) compare the
unified table with each layout declaration. Independent checks cover the
following cases.

- [Strong slot tests](../tests/test_strong_reference_slots.cpp) and the
  descriptor tests cover `CodeObject::lexical_qualname` and the name,
  qualified name and module on `Function`. The inventory previously omitted
  these fields. Their scanners already include them.
- [Cache rewrite tests](../tests/test_weak_reference_processing.cpp) check
  field selection, inactive data and non-pointer states. In the
  [live collection tests](../tests/test_gc_mark_phase.cpp),
  `CollectionRetainsCacheTargetsUntilCleared` gives each of the eight
  families sole ownership of a distinct guard cell. Invalidation preserves
  reachability. Clearing permits reuse. The pressure test also marks a
  function reachable only through a cache guard.
- Descriptor tests distinguish allocated and copied extents for four dynamic
  strong spans and one weak array
  (`Tuple`, `Instance`, `OverflowSlots`, `ValueArrayBacking`
  and `WeakValidityCellArrayBacking`). Live tests check initialized instance slots,
  overflow growth, list backing replacement and strong shape
  transitions. Separate object-size checks cover `BigInt`, `String`,
  `Shape` and `RawArrayBacking`.

[Bytes](../src/builtin_types/bytes.h) uses the same size helper for
allocation and descriptor queries. The descriptor test
`BytesExtentIncludesPayloadButStrongSpanStopsBeforeIt` independently
checks both allocated and copied sizes for 0, 1 and 17 bytes against
`sizeof(Bytes) + max(length, 1) - 1`. The strong span includes the
inherited cells and SMI count and stops before the payload.
[Iterator tests](../tests/test_bytes_iterator.cpp) cover the iterator's own
extent and source liveness.

## Relocation Constraints and Follow-up

- Native runtime roots, `CompilationUnit` storage, intern tables and compiler
  state have separate root contracts. Transient lookup results, views, and
  native borrows must follow the lifetime and safepoint rules in the
  [rooting policy](native-rooting-policies.md).
- `ValueArray` and `WeakValidityCellArray` exclusively own positive-capacity
  backings. The VM shares one immutable, zero-capacity validity backing. Growth
  replaces the edge. The old backing keeps its original extent until reclamation.
- `Instance` shape-derived sizing and lazy initialization remain unchanged.
  Future capacity shrinking is collector policy, not permission to scan or copy
  uninitialized tails.
- Movement must preserve logical identity and the validity of hashes cached in
  dict entries. Float NaN hashing is already address-independent.
- `CodeObject`, `Shape` and `jit::JitCodeObject` all declare native destruction
  hooks. [ThreadState::make_internal_raw](../src/runtime/thread_state.h) marks
  these layouts NonMoving before publication. Their native vectors, owned plans and external code storage
  require stable placement until there is a relocation strategy for them.
- `HandleChunk` stays stable because native handles point into its slots.
- File descriptors and any future finalization/native resource policy remain
  separate from tracing. Python finalizers, resurrection, weakref callbacks, and
  extension-owned opaque fields are not implemented here.

[Weak-reference unit tests](../tests/test_weak_reference_processing.cpp) use
fake liveness maps with physically live targets and restore surviving
substitutions before fixture teardown.
[Isolated real-layout evacuation tests](../tests/test_gc_real_layout_evacuation.cpp)
exercise forwarding and marks with external weak roots. The VM uses full
evacuation with stable sweep.
