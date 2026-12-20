# Native Layout Descriptors

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Partial; unified descriptor registry and live copy-extent query implemented; compact formulas remain future work |
| Scope | Descriptor-driven heap record sizing, strong scanning, weak processing, and native teardown |
| Owning layers | Heap metadata, runtime object layouts, allocator, and reclamation |
| Validated against | Stage 8j.6c header, descriptor and overflow tests (2026-12-13) |
| Supersedes | N/A |

## Current Model

Every VM heap record derives from `HeapObject`. Its eight-byte
[header](gc-object-header.md) holds the GC state, an eight-bit native layout
ID, a generation byte, a reserved byte and a 32-bit
property slot count. The layout ID
selects the reference scanner, size queries and optional native destructor.
Allocation remains concrete-type driven.

## Object and InlineSlotObject

[Object](../src/object_model/object.h) owns two adjacent strong references,
`shape` and `overflow_storage`. Even a layout without inline slots inherits
both fields. `InlineSlotObject` supplies inline storage access for layouts
such as `Instance`, `Function` and `ClassObject`. Each descriptor must cover
the initialized cells of its concrete layout. See the
[layout reference audit](native-layout-reference-audit.md) for the inventory.

## Unified Descriptor Registry

One NativeLayoutId-indexed table stores the layout metadata.

```cpp
struct NativeLayoutDescriptor
{
    ReferenceDescriptor references;
    ObjectSizeDescriptor object_size;
    size_t (*custom_copy_size_in_bytes)(const HeapObject *);
    void (*destroy)(HeapObject *);
};

const NativeLayoutDescriptor &
native_layout_descriptor_for(NativeLayoutId);
```

The [descriptor registry](../src/memory/native_layout_descriptor.h) validates
the reference and size descriptors at compile time. A custom-only layout
requires a strong scanner. Invalid and TestOnly entries remain invalid.

On current 64-bit targets each entry occupies 72 bytes. Reference metadata
uses 32 bytes, size metadata uses 24, and the optional copy-size and native
destruction callbacks use eight bytes each.

A null copy-size callback selects full-extent copying. Type-local overrides describe smaller copy
prefixes. Common full-extent layouts incur no extra indirect call in the query.
This is static metadata, not a per-object header change. It is a preparatory
layout query, not the final compact formula representation below; no performance
improvement is implied. Existing size-only, reclamation, and scanning consumers
continue to use their own descriptor parts without computing copy extents.

Descriptor-unification validation (2026-10-31): all 113 focused descriptor,
reclamation, reference-slot, weak-processing, and GC-adapter tests passed.
`ninja -C build-debug all check` passed with 2,301 tests passing, and
`ninja -C build-release all check` passed with 2,290 tests passing. Each full
suite skipped three tests because runtime JIT tiering is disabled and reported
one disabled test. These checks validate the registry migration, not production
copying collection.

Copy-extent query validation (2026-10-31, working tree based on `66ddedc0`):
120 focused tests passed. Full Debug `all check` passed 2,308 tests, and full
Release passed 2,297; each reported three existing runtime-JIT-disabled skips
and one disabled test. Coverage includes raw reserved capacity, lazy Instance
slots across mutation/deletion, zero-count placeholders, custom-only scanning,
and reference counts above `UINT32_MAX` without allocating their payloads.
Release disassembly confirms size-only queries do not compute copy extents or
acquire an extra call. The full query performs one descriptor lookup and retains
the existing custom size callbacks; compact formulas remain future work.

## Reference Descriptors

`ReferenceDescriptor` describes the ordinary strong span, whether a typed
custom scanner also runs, and an optional weak-unit visitor.

```cpp
enum class ReferenceKind : uint8_t {
    Custom,
    StaticSpan,
    DynamicSmiSpan,
    DynamicPropertyCountSpan,
};
```

`Custom` without a scanner is invalid. This also rejects an unfilled,
zero-initialized entry. A layout with no references declares an empty
static span instead.

`resolve_ordinary_reference_span(object, descriptor)` resolves the three
ordinary forms to an `OrdinaryReferenceSpan` containing a 64-bit
`value_offset_words` and a 64-bit `value_count`. It reads count metadata without
reading the reference cells.

The query describes one contiguous span inside the object's allocation. An
empty ordinary span is a supported result with a zero count. Custom handling
returns `std::nullopt`, which does not mean the object has no references.
The header-defined `visit_strong_reference_slots(object, visitor)` visits the
ordinary span when present, then uses the native layout ID to select any typed
custom scanner. Both loops pass `HeapReferenceSlot` to the same borrowed
callable. An ordinary span and a supplemental custom scanner may coexist.
Every registered custom-only layout must supply a custom scanner. The
descriptor derives scanner availability from the registered type, and table
validation checks that structural requirement.

The three custom scanners expose:

- `CodeObject`: shape, overflow storage, direct managed members, keyword-remap
  backing handles, native constant-table entries, and owned keyword names in
  expanded-call cache plans. VM-array wrappers expose their backing handles;
  their elements are visited later when those backing objects are scanned.
- `Shape`: class, every owned descriptor name including latent descriptors,
  and each transition's owned name and successor shape.
- `JitCodeObject`: only its tagged constant-pool prefix, not untagged pool data
  or executable addresses.

Enumeration is not recursive. Distinct cells containing the same pointer are
visited separately. The [strong scanner](../src/bytecode/code_object_strong_slots.h)
visits active managed inline cache fields as required by the
[tracing cache contract](generational-copying-gc.md#inline-cache-references).
Shape transition targets are strong. Native pointers such as
CodeObject's `compilation_unit` are not heap-reference cells; roots owned by native runtime
structures require a separate audit. Scanning alone does not imply relocation safety. The per-layout field inventory and
remaining movement prerequisites are recorded in the
[Native Layout Reference Audit](native-layout-reference-audit.md).

During enumeration, the visitor must keep slot storage valid and avoid
managed allocation, safepoints, Python execution and container mutation.

`visit_weak_reference_units(object, visitor)` invokes the optional descriptor
hook. The movable `WeakReference` exposes its referent. Shape transitions
and CodeObject caches use strong scanning. The isolated cache repair tests
exercise weak units separately.
A borrowed `WeakResolver` reports Resolved, Pending, or Dead. Early
repair leaves unresolved fields unchanged and defers only their exact unit;
after strong closure, late resolution reports unforwarded source targets dead.
It must not mark or dereference dead inputs, allocate managed objects, or
reenter the VM. Unit addresses must remain valid through late repair. See
[Weak Repair Units](gc-weak-repair-units.md) for the repair protocol.

## Dynamic Counts

Dynamic spans use one of two count sources:

- `DynamicSmiSpan`: an SMI `Value` member at a fixed word offset.
- `DynamicPropertyCountSpan`: `HeapObject::property_slot_count()`.

The scanner computes the span length in cells.

```cpp
dynamic_count * count_multiplier + additional_reference_count
```

The multiplier defaults to one. A scaled SMI span can count initialized records
instead of individual cells. `DictBacking` stores the entry count and uses a
multiplier of three for each key, value and tagged hash. Deleted entries retain
their position with cleared cells until compaction. The scanner skips spare
entry capacity and the trailing raw buckets. A moving copy includes the buckets,
so its extent is the full allocation.

For `Instance`, the property slot count is the initialized inline-slot prefix.
Unused inline capacity remains uninitialized. The instance's current `Shape`
describes inline capacity and attribute storage locations; its slot frontier
also describes the initialized inline prefix after a completed mutation.

## Object Size Descriptors

Object-size descriptors answer a separate question:

```text
How many bytes does this object's current layout require, including spare capacity?
```

The opaque query is:

```cpp
object_size_in_bytes(const HeapObject *obj);
```

It dispatches by `NativeLayoutId` and uses:

- `ObjectSizeKind::StaticSize` for `sizeof(T)`
- `ObjectSizeKind::Custom` for type-local dynamic helpers

Allocation does not use the opaque descriptor dispatch. Allocation sites know
the concrete C++ type and use:

```cpp
sizeof(T)                     // static-size layouts
T::allocation_size_for(...)   // dynamic/custom-size layouts
```

This keeps allocation type-directed while still allowing validation, accounting,
debugging, and slab policy code to query opaque object extents.

These queries describe the allocation requirement of the current layout. They
do not report allocator rounding, an older oversized reservation retained after
a future capacity shrink, or the initialized prefix safe to copy. Collector
policy chooses any different evacuation destination size separately.

## Unified Layout Query Design

The existing composite registry is the first step. The later query representation
should primarily contain compact formulas, not one indirect query function per
layout. An inline query
evaluates those formulas and returns the complete scalar description needed by
allocation accounting, copying, tracing, slot repair and native teardown:

```cpp
struct NativeLayoutInfo
{
    size_t allocated_size;
    size_t copy_size;

    std::optional<OrdinaryReferenceSpan> strong_span;
};
```

Both byte extents are non-optional. `strong_span` retains the existing 64-bit
offset and count: an absent span requires custom scanning, whereas a present
empty span has zero ordinary strong cells. Supplemental custom scanners remain
independent and must still run. The first query uses the existing descriptor
parts plus an optional type-local custom copy-size callback; a null callback
means copy the complete object extent. It does not migrate formulas, enable relocation, or add movement admission. The compact formulas
below remain a later representation change.

The current descriptors establish the expected distribution:

- most layouts have a static object size and static strong span;
- `Tuple`, `ValueArrayBacking`, and `DictBacking` read a dynamic count
  from an SMI field;
- `Instance` uses its shape for allocated capacity and
  `property_slot_count` for its initialized inline prefix and reference count;
- `OverflowSlots` uses the same header field for its full capacity, including
  scanning, allocation and copy extent queries;
- most existing custom size helpers are `base + count * stride` formulas;
- `CodeObject`, `Shape`, and `JitCodeObject` have custom strong scanning and
  separate native destruction.

The common representation should preserve those LUT and arithmetic paths:

```cpp
enum class CountFieldKind : uint8_t
{
    PropertySlotCount,
    SmiField,
    IntegerField,
};

struct CountFieldSource
{
    uint16_t field_offset_words;
    CountFieldKind field_kind;
};

struct CountFormula
{
    uint32_t addend;
    uint16_t field_offset_words;
    uint8_t multiplier;
    CountFieldKind field_kind;
};

struct ExtentDescriptor
{
    size_t base_size;
    size_t element_size;
    CountFieldSource allocated_field;
    CountFieldSource copy_field;
};

struct StrongSpanDescriptor
{
    uint64_t value_offset_words;
    CountFormula count;
};
```

Every count uses the same affine form:

```text
count = multiplier * field_value + addend
```

A static count `c` uses `multiplier = 0` and `addend = c`; no field is read.
A dynamic SMI, integer, or property slot count normally uses `multiplier = 1` and
the existing additional count as `addend`. There is no separate constant source
or constant-field encoding. The compact formula is eight bytes. Evaluation
must preserve the current 64-bit ordinary-span count contract; the compact
encoding must not impose a new `uint32_t` limit on dynamic counts.

The inline common query performs one `NativeLayoutId`-indexed table lookup,
loads only the selected count fields, and applies straight-line arithmetic:

```cpp
allocated_size = extent.base_size + extent.element_size *
                 read(extent.allocated_field, obj);
copy_size = extent.base_size + extent.element_size *
            read(extent.copy_field, obj);
strong_value_count = evaluate(strong_span.count, obj);
```

Static layouts require no object-dependent count load. Property slot and SMI
layouts add one field load and arithmetic. Only a descriptor with a non-null
`custom_query` takes an indirect call.

### Byte Extents

`allocated_size` is the complete allocation extent, including spare capacity.
It is the number of bytes a copying collector reserves for the destination.

`copy_size` is the source prefix to preserve byte-for-byte. It is a copy bound,
not a count of constructed elements or permission to interpret raw storage as
managed values. RawArrayBacking copies its complete extent, including spare
capacity, and has an empty ordinary strong span. No backing-local initialized
frontier or eager clearing is required. Lazy Instance slots instead use their
initialized prefix, and unused trailing placeholders need not be copied.
The invariant is:

```text
copy_size <= allocated_size
```

A copying path uses both values returned by the inline query:

```cpp
NativeLayoutInfo layout = native_layout_info(obj);
HeapObject *dst = allocate(layout.allocated_size);
memcpy(dst, obj, layout.copy_size);
```

Spare capacity is reserved even when excluded from the copy prefix. Raw storage
is copied opaquely, without typed element reads or pointer scanning. Shrinking
a copied allocation is explicit collector policy, not an implicit descriptor
behavior.

Knowing both extents does not make an object safe to copy. The space containing
the object determines whether the collector evacuates it. A moving space admits
only layouts compatible with bulk discard, as described below.

Allocated and copy extents share one byte formula in the later representation:

```text
extent = base_size + element_size * field_value
```

They may read different fields. A capacity-backed object normally uses capacity
for `allocated_field` and logical size for `copy_field`. An object that
initializes its complete capacity uses the same field for both. A static extent
uses `base_size = sizeof(T)` and `element_size = 0`, so neither field is read. A
layout whose allocated and copy extents do not share the same base and
element sizes uses the rare custom query.

### Extent Source Invariant

Extent metadata may come from the object, the descriptor LUT, or the object's
shape. Shape-derived layout queries must work before ordinary strong-reference
repair: source metadata must remain readable during evacuation, including when
the shape has already been forwarded. The collector's forwarding representation
and metadata access must preserve this contract. It must not require recursively
tracing a shape's outgoing references merely to determine an instance's extent.

`Instance` retains lazy inline-slot initialization:

- allocation calls `Instance::allocation_size_for(ClassObject *)`, which obtains
  inline capacity from the class's instance root `Shape`;
- `Instance::object_size_in_bytes()` uses the instance's current shape's inline
  capacity;
- the property slot count grows as inline slots are lazily initialized,
  so it records initialized usage rather than physical allocation capacity.

The allocated-size helper reports full capacity from construction onward, while
tracing uses only the initialized inline prefix. The unified
query preserves that distinction for copying:

```text
allocated_size    = sizeof(Instance) + sizeof(Value) * shape.inline_capacity
copy_size         = sizeof(Instance) + sizeof(Value) * property_slot_count
strong_span.count = inherited strong cells + property_slot_count
```

After a completed mutation, `property_slot_count` agrees with
`min(shape.next_slot_index, shape.inline_capacity)`. Deleted slots remain
initialized as `not_present`; deletion does not reduce the frontier. A shape
change and initialization of a newly claimed slot must not expose an invalid
initialized span at a collection safepoint.

### Future Instance Capacity Shrinking

A class may initially reserve generous inline capacity, then use allocation
profiling to choose a smaller capacity. At the shrink point, the new capacity
must cover the maximum inline-slot frontier already reached by its instances.
Every existing inline storage location therefore remains inline. Subsequent
attribute growth beyond the reduced capacity uses overflow storage.

The reduced capacity must govern subsequent shape transitions, including
transitions used by instances allocated before the shrink. Cached transitions
must not allow those instances to claim discarded inline capacity. The exact
profiling threshold and shape-update mechanism remain future implementation
work.

Existing allocations can retain their excess bytes until evacuation. A copying
collector then allocates the reduced extent and copies only the initialized
prefix; no existing values need to move between inline and overflow storage.
Allocator accounting or source-space walking must distinguish the original
reservation from the reduced destination extent when necessary. Shrinking
must be an explicit evacuation policy, rather than silently conflating those
two sizes in the ordinary layout query.

Lazy initialization remains the initial policy. Once capacity shrinking exists,
measure whether clearing the full, usually smaller capacity is cheap enough to
simplify initialized-prefix tracking.

### Layout Audit

The layout audit should flag any native ID with:

- managed metadata dependencies without a defined forwarding-safe query path;
- allocation capacity that cannot be recovered through its declared source;
- uninitialized slots included in a typed/traced span, or required live bytes
  omitted from the copy prefix (opaque raw spare capacity may be copied);
- logical size conflated with physical capacity;
- a count mutated during backing ownership transfer;
- a property slot count that exceeds its declared representation;
- undocumented alignment, rounding, or minimum-capacity rules.

### Managed Value Span

An ordinary span begins at `value_offset_words` and covers
`strong_value_count` contiguous cells to trace and rewrite.

A copying collector traces and repairs the strong span in one pass:

```cpp
if(layout.strong_span)
{
    visit_ordinary_reference_slots(obj, *layout.strong_span,
        [&](HeapReferenceSlot slot) { /* evacuate and repair pointer cells */ });
}
// Also run the descriptor's supplemental custom scanner, when present.
```

Weak references are not part of this span. A weak-reference object still has
the ordinary strong `shape` slot, so its `strong_value_count` is one, while its
target is exposed only through the separate weak operation described below.
A validity-cell backing has zero strong slots. Capacity determines the byte
extent, while size bounds the [weak repair unit](gc-weak-repair-units.md).

### Custom Layout Policy

Some layouts cannot be fully represented by byte extents and one contiguous
`Value` span. The later formula-based descriptor is intended to retain cold
custom operations. This sketch is its target shape, not the current composite
registry's field list:

```cpp
struct NativeLayoutDescriptor
{
    ExtentDescriptor extent;
    StrongSpanDescriptor strong_span;

    NativeLayoutInfo (*custom_query)(const HeapObject *);

    bool has_custom_strong_slots;
    void (*visit_weak_units)(HeapObject *, WeakUnitVisitor);

    void (*destroy)(HeapObject *);
    HeapObject *(*relocate)(HeapObject *source, void *destination);
};
```

A custom strong operation supplements the ordinary span with strong owned slots
stored in C++ containers, pointer arrays, or other non-contiguous storage.
Those references are followed and rewritten during strong closure.

`visit_weak_units` enumerates address/callback handles. Their callbacks can
repair already-resolved fields early and report Pending without skipping other
active fields. After strong closure the remaining units are repaired with the
late resolver: surviving targets are rewritten and unreached targets are dead.
In the isolated IC tests one dead dependency clears the complete entry and
payload. Production tracing follows cache dependencies during strong closure.
See [Weak Repair Units](gc-weak-repair-units.md) for lifetime and reset rules.

The optional `destroy` callback tears down native resources without walking
managed edges.

Reference enumeration and destruction are independent capabilities. An ordinary
strong span, additional custom strong scanning, and custom destruction may all
be present on the same layout. The current custom-only layouts
`CodeObject`, `Shape`, and `JitCodeObject` must each expose their strong
references for scanning and rewriting, plus separate weak processing where
applicable. Their eventual non-moving placement does not exempt references to
movable objects from repair. For `JitCodeObject`, scanning includes the tagged
constant-pool slots outside the object's own allocation.

`relocate` is used only when an object resides in a moving space. A null
callback means the collector copies `copy_size` bytes into the already
allocated destination. A non-null callback constructs the live destination in
that storage without allocating, safepointing, executing Python, or failing.
The callback is not an object policy: objects in stable spaces are not relocated
regardless of whether their descriptor provides it.

These are layout-level escape hatches, not per-slot policy in the common path.
The exact callback representation should follow existing low-overhead project
patterns and must not require virtual dispatch on every object.

All callback fields are nullable. A null `custom_query` selects the LUT/formula
path. A null custom strong callback means the ordinary strong span is complete.
A null weak callback means the object is not added to weak work. Null destroy, and relocate callbacks likewise select the ordinary behavior or no
operation appropriate to the containing space.

A moving space is bulk discarded after evacuation. It must therefore reject any
layout with a non-null `destroy` callback: otherwise dead from-space objects
would have to be traversed solely to release their native resources. A custom
relocator is permitted only when dead source objects remain safely abandonable.
It cannot make ownership of external allocations safe, because an unreachable
source would still leak them.

Stable spaces may contain layouts with or without custom destruction and ignore
the relocation callback. Large objects may use stable space because of size,
while layouts such as `CodeObject` use it because destruction is required. The
object's address range or allocator metadata identifies its space; relocation
policy is not stored in the object or native-layout descriptor.

### Refactor Sequence

1. Introduce `NativeLayoutInfo`, affine count and extent formulas, and one
   `NativeLayoutDescriptor` table.
2. Generate static LUT entries from the existing declaration macros.
3. Convert SMI-count and property-counted layouts to formula entries without
   indirect query calls.
4. Keep native destruction independent of strong and weak scanning.
5. Move opaque object-size queries from `ObjectSizeDescriptor` to
   `allocated_size`.
6. Audit allocated, initialized, and strong count sources for every native ID;
   retain lazy instance initialization and its shape-derived allocated size,
   and establish forwarding-safe access to layout metadata.
7. Populate and test `copy_size` without changing allocation or copying
   behavior.
8. Add non-moving trace/update validation over the ordinary spans.
9. Add debug allocation checks that reject destructor-requiring layouts from
   moving spaces and verify custom relocation contracts.

## Declaration Macros

Native layout facts are declared near each C++ class definition with class-local
macros from `native_layout_declarations.h`.

The following declarations describe references and native destruction.

```cpp
CL_DECLARE_EMPTY_VALUE_SPAN(type)
CL_DECLARE_STATIC_VALUE_SPAN(type, first_value_member, count_expr)
CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(type, base_type, own_count_expr)
CL_DECLARE_DYNAMIC_SMI_VALUE_SPAN(type, count_member, first_value_member,
                                  additional_reference_count_expr)
CL_DECLARE_SCALED_SMI_VALUE_SPAN(type, count_member, first_value_member,
                                 additional_reference_count_expr, multiplier)
CL_DECLARE_DYNAMIC_SMI_VALUE_SPAN_EXTENDS(type, base_type, count_member,
                                          own_additional_reference_count_expr)
CL_DECLARE_DYNAMIC_PROPERTY_COUNT_VALUE_SPAN(type, first_value_member,
                                  additional_reference_count_expr)
CL_DECLARE_DYNAMIC_PROPERTY_COUNT_VALUE_SPAN_EXTENDS(type, base_type,
                                          own_additional_reference_count_expr)
CL_DECLARE_CUSTOM_STRONG_SLOTS(type)
CL_DECLARE_NATIVE_DESTROY(type, function)
CL_DECLARE_VISIT_WEAK_UNITS(type, function)
```

Object-size declarations:

```cpp
CL_DECLARE_STATIC_OBJECT_SIZE(type)
CL_DECLARE_CUSTOM_OBJECT_SIZE(type, function)
CL_DECLARE_CUSTOM_COPY_SIZE(type, function)
```

Without a custom copy-size declaration, the query returns the full object size
as its copy size. `Instance`, Tuple, OverflowSlots, ValueArrayBacking, and
WeakValidityCellArrayBacking override this to omit lazy slots or unused placeholders.
RawArrayBacking deliberately retains full-extent byte copying and an empty
ordinary strong span.

The `EXTENDS` reference declarations inherit the base type's reference span start
and add the derived type's owned-cell count. The base reference kind must be
`StaticSpan`, which keeps inherited dynamic spans from becoming ambiguous.

`Object` declares the two-cell span starting at `shape`. Derived layouts
extend this span or supply a custom scanner.

## Registration And Lookup

Each entry in [the registry](../src/memory/native_layout_registry.h) names
one concrete C++ type, for example `V(Float)`. Collectible allocation requires
`IsRegisteredNativeLayout<T>::value` for the exact type. A derived C++ class
must register separately even when it inherits layout metadata.

[`HeapObject`](../src/object_model/heap_object.h) declares `mobility` as
`Mobility::Movable` by default. `CodeObject`, `jit::JitCodeObject` and `Shape`
declare `Mobility::Stable` because they require native destruction. `HandleChunk`
also declares stable mobility because native handles point into its slots.
Allocation selects the heap at compile time using `T::mobility`. The descriptor
builder requires movable types to be trivially copyable and trivially
destructible with no native destruction hook.

The descriptor header includes [the concrete layout definitions](../src/memory/native_layout_types.h)
and expands the same registry into `NativeLayoutTraits<type::native_layout>`
specializations.

Ordinary descriptor users should include `native_layout_descriptor.h`, not the
registry directly. The descriptor header builds one constexpr table containing
reference, size, copy and destruction metadata from the registered traits.

The registered native layouts currently include:

- Python-visible object layouts: `List`, `Tuple`, `RangeIterator`,
  `TupleIterator`, `ListIterator`, `ExceptionObject`, `StopIterationObject`,
  `Function`, `Dict`, `String`, `Instance`, `CodeObject`, `ClassObject`
- internal heap records: `ValidityCell`, `Scope`, `Shape`, `OverflowSlots`,
  `RawArrayBacking`, `ValueArrayBacking`, `DictBacking`, `WeakValidityCellArrayBacking`, `HandleChunk`

`NativeLayoutId::TestOnly` is intentionally allowed to remain invalid while the
remaining test-only uses are parked.

## Representative Current Layout Classification

This table records the layouts most relevant to the current descriptor
mechanics; the registry remains the exhaustive source of registered IDs.

| Native layout | References | Object size |
|---|---|---|
| `List` | `StaticSpan` | static |
| `Tuple` | `DynamicSmiSpan` from `size_value` | custom from tuple length |
| `RangeIterator` | `StaticSpan` | static |
| `TupleIterator` | `StaticSpan` | static |
| `ListIterator` | `StaticSpan` | static |
| `ExceptionObject` | `StaticSpan` via `InlineSlotObject` | static |
| `StopIterationObject` | `StaticSpan` via `ExceptionObject` | static |
| `Function` | `StaticSpan` via `InlineSlotObject` | static |
| `Dict` | `StaticSpan` | static |
| `DictBacking` | `DynamicSmiSpan` with three cells per initialized entry | custom from bucket count |
| `String` | `StaticSpan` | custom from character count |
| `Instance` | `DynamicPropertyCountSpan` via `InlineSlotObject` | custom from shape inline capacity |
| `CodeObject` | `Custom` | static |
| `JitCodeObject` | `Custom` | static |
| `ClassObject` | `StaticSpan` via `InlineSlotObject` | static |
| `ValidityCell` | empty `StaticSpan` | static |
| `Scope` | `StaticSpan` | static |
| `Shape` | `Custom` | custom from property count |
| `OverflowSlots` | `DynamicPropertyCountSpan` | custom from capacity |
| `RawArrayBacking` | empty `StaticSpan` | custom from storage bytes |
| `ValueArrayBacking` | `DynamicSmiSpan` | custom from value-cell count |
| `WeakValidityCellArrayBacking` | Empty strong span, one coordinated weak unit | custom from capacity |
| `HandleChunk` | `StaticSpan` | static |

## Teardown Rules

After weak repair, stable sweep enumerates dead slots. For each one,
[`destroy_stable_object`](../src/gc/clover_heap_adapter.h) reads the native
layout ID and calls `descriptor.destroy` if present. Sweep publishes reusable
slots only after retirement. Destructors can release native storage but
cannot depend on any other managed object still being alive. Sweep neither
walks nor clears managed references during destruction.

## Future Extension Boundary

Public C-extension compatibility may eventually need an explicit extension
descriptor kind or bridge around CPython-style `tp_dealloc`. That is not the
same as today's internal native destruction. The future bridge must define
resurrection, finalizer, weakref, and thread-state behavior explicitly before it
can run arbitrary extension teardown.
