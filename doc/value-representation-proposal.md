# Tagged pointers and immediate floats

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Not started |
| Scope | Unified `Tagged<T>` handles, managed storage, 64-bit encoding, float identity and shapes, and collector and JIT boundaries |
| Owning layers | Object model owns encoding and identity. The heap owns object addresses and lifetime metadata. The interpreter and JIT implement the same value semantics. |
| Validated against | CloverVM `6b707a34` for the existing interfaces and `9d2de36c` for the string equality experiments on 2026-12-20 |
| Supersedes | N/A. [Value representation](value-representation.md) remains the implemented contract. |

## Decision

Use one `Tagged<T>` template for all managed values. The type parameter
describes which values the word may hold. `Value` accepts any valid tagged
word. `PythonValue` accepts only values that can be exposed to Python.
Keep internal heap references tagged too. Untag on dereference so C++
methods receive an ordinary `this` pointer and ordinary GC spans stay uniform.

Use bit zero to distinguish every heap reference in a `Value` from every
immediate. Use two low bits for self-tagged doubles and four for small
integers. This retains direct tagged integer addition, a single-bit pointer
test and the existing two-test truthiness fast path. Common float results
can travel through ordinary interpreter slots, arguments and containers
without allocation.

An immediate float has identity by bit pattern, which changes observable
Python behavior. Sharing one heap tag also removes the shortcut for
rejecting unequal interned strings during name lookup.

## One tagged value type

Each `Tagged<T>` holds one machine word. Use aliases for the broad value
types and compile-time unions for alternatives. The encoded word itself
identifies the alternative, so a union needs no additional discriminator.

```cpp
using Value = Tagged<Any>;
using PythonValue = Tagged<PythonAny>;

template<typename T>
using Optional = Union<T, None>;

using CLInt = Union<SMI, BigInt>;
using CLFloat = Union<SmallFloat, Float>;
```

Keep the physical hierarchy. [HeapObject](../src/object_model/heap_object.h)
provides the common heap header. [Object](../src/object_model/object.h)
adds Python object state. Python visibility and heap residency overlap.

| Example | Widens to `Value` | Widens to `PythonValue` | Widens to `Tagged<HeapObject>` |
|---|---|---|---|
| `Tagged<String>` | Yes | Yes | Yes |
| `Tagged<Shape>` | Yes | No | Yes |
| `Tagged<SMI>` | Yes | Yes | No |
| `Tagged<CLFloat>` | Yes | Yes | No |
| `not_present` or `exception_marker` | Yes | No | No |

Allow implicit widening only when every possible source value belongs to
the destination type. Narrowing requires a check or an established proof.
Neither conversion changes the word. A pointer test alone cannot prove
Python visibility. Use `PythonValue` at Python-facing boundaries and
`Expected<PythonValue>` for fallible results. The exception marker encodes
failure and can never be a successful Python result.

### Absence and storage

`Tagged<Optional<Shape>>` holds either a tagged shape or Python `None`.
Initialize an absent field with the encoded `None` word. Zero encodes SMI
zero and is invalid for this field. Narrow to `Tagged<Shape>` before
dereferencing. Where `None` is a valid payload and absence must be distinct,
use an explicit alternative such as `not_present` in a VM-internal slot.

Give members, roots and views the semantic type directly. `Member<T>`
stores a `Tagged<T>`, an owning root keeps it live, and `Borrowed<T>`
reads it from an existing traced cell. For example, the shape field in
`Object` can be absent during bootstrap. The string hash cache can likewise
be empty before the first hash computation.

```cpp
// Object
Member<Optional<Shape>> shape;
Member<Optional<OverflowSlots>> overflow_storage;

// String
Member<Optional<SMI>> cached_hash;
```

Replace the parallel [heap pointer](../src/object_model/heap_ptr.h) and
[root](../src/memory/root.h) families. In the table, use `Optional<T>` in
place of `T` wherever the old pointer can be null.

| Current spelling | Proposed spelling |
|---|---|
| `TValue<T>` or `HeapPtr<T>` | `Tagged<T>` |
| `Member<TValue<T>>` or `MemberHeapPtr<T>` | `Member<T>` |
| `StackRoot<TValue<T>>` or `StackHeapRoot<T>` | `StackRoot<T>` |
| `RegisteredRoot<TValue<T>>` or `RegisteredHeapRoot<T>` | `RegisteredRoot<T>` |
| `Borrowed<TValue<T>>` or `BorrowedHeap<T>` | `Borrowed<T>` over a tagged cell |
| `RegisteredBorrowedRoot<TValue<T>>` or `RegisteredBorrowedHeapRoot<T>` | `RegisteredBorrowedRoot<T>` over a tagged cell |

Remove `HeapRoot` and the raw heap arm of the [owned root cell](../src/memory/root_policy.h).
One `Value` cell suffices. Keep stack lifetime, registration and borrowing
as separate policies. A writable alias must preserve the cell's declared
type throughout a borrow. Migrate borrowed storage itself before switching
its views. Native owners that require a real `T**` need the explicit raw
slot boundary described below.

## Word layout

Read patterns from the least significant end of the word. Each `x` is a
payload bit. The rows with fixed hexadecimal values specify the entire word.

| Low bits | Meaning | Encoding |
|---|---|---|
| `xxx1` | Heap reference | Aligned object address + 1 |
| `xx10` | Immediate float (`SmallFloat`) | Biased and rotated binary64 bits |
| `0000` | SMI | Signed 60-bit integer shifted left four bits |
| `0100` | None | `0x04` |
| `1000` | Boolean | `False = 0x08`, `True = 0x18` |
| `1100` | Missing value | `not_present = 0x0C` |
| `1100` | Ellipsis | `0x1C` |
| `1100` | NotImplemented | `0x2C` |
| `1100` | Pending exception marker | `exception_marker = 0x3C` |

Other words in the singleton families are reserved. Both VM sentinels are
fixed constants. There is no payload in `not_present`. Test the full word.
Neither sentinel may reach Python truth conversion.

An SMI ranges from −2⁵⁹ through 2⁵⁹ − 1. Encode with an unsigned shift.
Signed overflow on addition or subtraction of the tagged words detects
overflow of the SMI range. Clearing bit 3 of a known boolean yields its SMI.
A zero-filled word still denotes integer zero.

### Classification and truthiness

For an unsigned 64-bit word `v`, the following tests assume a valid encoding.

| Question | Test |
|---|---|
| Heap reference? | `(v & 1) != 0` |
| Immediate float? | `(v & 3) == 2` |
| SMI? | `(v & 15) == 0` |
| Boolean? | `(v & 15) == 8` |
| SMI or boolean? | `(v & 7) == 0` |
| Needs float or heap truth conversion? | `(v & 3) != 0` |

Only SMIs and booleans have three low zero bits. When an operation accepts
both as integers, one test followed by an arithmetic right shift extracts
the signed payload directly. On AArch64 the mask fits a logical immediate.

```asm
tst x0, #7
b.ne slow_path
asr x0, x0, #4
```

This yields 0 for `False`, 1 for `True` and the original integer for every
SMI. Operations that distinguish the two types still check the full tag.

The branch fast path requires a `PythonValue`. A generic `Value` may
contain a VM sentinel or an internal heap record.

```cpp
if (v & 3)
    return float_or_heap_truth(v);
return (v & ~uint64_t{15}) != 0;
```

The mask makes integer zero, `False` and `None` false. `Ellipsis` and
`NotImplemented` are true under [CloverVM's current policy](python-deviations.md#notimplemented-retains-its-older-boolean-behavior).
Changing that policy requires revisiting this test. The slow path checks
immediate floats for either signed zero and dispatches heap truth protocols
as usual. A float may have bit 3 set, so that bit cannot classify pointers.

## Float encoding

Use the [Plush encoding](https://github.com/maximecb/plush/blob/07d38782/src/value.rs)
based on [Float Self-Tagging](https://arxiv.org/abs/2411.16544). All arithmetic
on the bit pattern wraps modulo 2⁶⁴. Keep the original bits for the boxed path.

```cpp
constexpr uint64_t bias = 0x6810000000000000ULL;
uint64_t bits = std::bit_cast<uint64_t>(number);
uint64_t candidate = std::rotl(bits + bias, 4);
if ((candidate & 3) == 2)
    return immediate_float(candidate);
return box_float(number);
```

For a known immediate float, decode with
`std::bit_cast<double>(std::rotr(v, 4) - bias)`. The rotation places two
exponent bits in the tag. The sign and all 52 stored fraction bits survive.
The encoding does no floating-point arithmetic or NaN canonicalization.

| IEEE exponent field | Inline values of either sign |
|---|---|
| 0 | Zero and all subnormals |
| 1–126 | Normal exponents −1022 through −897 |
| 895–1150 | Normal exponents −128 through +127 |
| 1919–2046 | Normal exponents +896 through +1023 |
| 2047 | Infinities and NaNs |

The central band covers magnitudes from 2⁻¹²⁸ inclusive to 2¹²⁸ exclusive.
Box exponent fields 127–894 and 1151–1918. For example, `2.0**127` fits
inline and doubling it produces a boxed result. Halving that result can
produce an immediate again.

### Identity and equality

Choose the representation of a newly produced exact builtin float from its
bits. An existing object passed through unchanged keeps its representation.
Float subclasses remain heap objects with their own identity and behavior.

| Operation | Rule |
|---|---|
| `is` on two immediate floats | Compare encoded words, as for SMIs |
| `is` on two boxed floats | Compare object identity, preserved through relocation |
| `is` across representations | False |
| Numeric comparison | Compare the numeric values under Python's comparison rules |
| Hashing | Preserve numeric hash compatibility across equal floats and integers, including signed zeros |

Two independently computed immediate `1.5` results have the same identity.
Two independently allocated boxes for the same large value have distinct
identities. An assignment preserves identity in both cases. This is a
deliberate compatibility difference from CPython.

Positive and negative zero compare equal and have distinct identities.
Two immediate NaNs with the same bits have the same identity and still
compare unequal numerically. A container's identity shortcut can therefore
find a separately produced NaN with matching bits. Identity-based hashing
and any exposed identity token must agree with this rule. A word-equality
shortcut alone cannot implement float `==`.

### Shapes and optimized execution

`SmallFloat` and boxed `Float` have distinct representation shapes and one
Python type, `float`. Normalize all four low-nibble patterns of an immediate
float to one shape. The singleton family needs exact-word discrimination
where its members have different Python types. A generic low-nibble lookup
in [ShapeKey](../src/object_model/shape_key.h) would get both cases wrong.
Store the heap case of a shape key as a tagged shape reference. Keep inline
keys and the invalid key distinguishable from references. Strong tracing
and weak repair must preserve the tag when a shape moves.

A cache specialized for one float shape must guard that shape. An exact
builtin float operation can accept either shape by selecting the matching
decode or heap load. Even two immediate operands can produce either result
shape. Omit result classification only when the result representation is proven.

This refines the proposed [virtual representation design](jit-semantic-ir-virtual-representations.md).
Compiled code may carry raw F64 payloads until a tagged use or recovery.
At that point, encode an immediate when eligible. Otherwise materialize
once per new virtual identity and share the box across aliases. Reuse an
existing box whenever its identity is observable. Equal payloads alone
cannot justify merging two potentially boxed results. Apply the same rule
to snapshot-only boxing in [transition programs](jit-transition-program.md).

## Tagged storage and C++ dereference

An object at `0x1000` has the word `0x1001` in every managed reference
slot. Narrowing a `Value` to a `Tagged<String>` keeps those bits. Only
access to the C++ object needs the address `0x1000`.
Follow the pattern of [V8's `Tagged<T>`](https://github.com/v8/v8/blob/99177362ac46dcf8e111ff74b922fa3f7b95420d/src/objects/tagged.h#L740-L801).

```cpp
auto text = Tagged<String>::from_value_assumed(value); // after a type check
auto length = text->count.extract();                   // ordinary field access
String *raw = text.extract();                          // explicit native access
```

Provide `operator->` only for types guaranteed to denote a heap object.
It delegates to `extract()`, which subtracts one from the tagged word and
returns a real `T*`. SMIs have no dereference operation. Narrow a
`Tagged<CLFloat>` to `Tagged<Float>` before accessing a boxed float.
Centralize the inverse conversion in the object model. Never store an odd address in
a C++ pointer or alias a tagged word through a `T**`.

### Storage and relocation

| Storage | Contents | After moving the target to P |
|---|---|---|
| Managed slots, including `Member<T>` and VM-owned roots | Tagged word | Write P + 1 for a reference, leave immediates unchanged |
| Explicitly registered native `T**` borrowing an existing raw slot | Actual pointer or null | Write P through the raw slot |
| Temporary C++ `T*`, including `this` | Actual address | Reload from a live root after a safepoint |

Keep [ordinary reference spans](../src/memory/native_layout_descriptor.h)
uniform. [HeapReferenceSlot](../src/memory/heap_reference_slot.h) can skip
even words, decode odd words for tracing and retag replacements. No per-field
format map is needed. Register borrowed raw slots separately so the collector
knows their format from the registration. A raw address such as `0x1000`
would otherwise look like SMI 256. A tagged wrapper alone does not root a
value. Follow the [native rooting policy](native-rooting-policies.md).

- Preserve tagged storage in scanned native containers, managed frame slots,
  inline caches, JIT constant pools and transition programs. Keep weak slots
  weak and retag surviving targets during repair.
- Both collectible and immortal objects use the same tag. Move lifetime
  classification to heap metadata. Audit the [write barrier](../src/gc/write_barrier.h),
  [tracing and weak liveness](../src/gc/clover_heap_adapter.h), forwarding
  headers and allocator layout. Retain the distinction between immortal
  and merely non-moving objects. String equality needs a separate proof
  of interning before unequal pointers can establish unequal strings.
- Update native interfaces, interpreter handlers, JIT guards, constant
  pools and transition code together. Raw addresses and tagged words must
  agree on the storage convention at each boundary.

On AArch64 a load of a field at byte offset 8 can use
`ldur x0, [x1, #7]` with a tagged base. The effective address remains
aligned. Larger offsets or repeated uses may favor untagging once. Tagging
no longer requires 32-byte allocation granules. Actual object alignment
and slab stride remain allocator decisions.

## String equality with one heap tag

Today [`string_eq`](../src/builtin_types/str.h) accepts identical pointers
and rejects distinct pointers when both strings carry the immortal tag.
Without that tag, a [shape lookup](../src/object_model/shape.cpp) can end
up comparing characters for every rejected name. Two alternatives recover
most of the lost throughput.

- **Interned bit.** Set one bit in the reserved byte of
  [`HeapHeader`](../src/object_model/heap_header.h) when the intern pool
  creates a string. After a pointer mismatch, reject if both bits are set.
- **Cached hashes.** Populate `String::cached_hash` once on a miss in the
  [intern factory](../src/runtime/virtual_machine.h). The pool hashes its
  native key separately. Reject unequal hashes whenever both are present,
  including for ordinary strings that already have cached hashes.

### Testing both hash caches with one OR

Each `Member<Optional<SMI>>` cache holds an SMI or `None`. Read the raw
tagged words so a single mask test can check both for absence. This works
because `value_none` is
a single bit that every SMI clears, currently `0x01` and here `0x04`.

```cpp
if (a.raw_value().as.integer == b.raw_value().as.integer)
    return true;
const auto ah = a->cached_hash.raw_value().as.integer;
const auto bh = b->cached_hash.raw_value().as.integer;
if (ah != bh && ((ah | bh) & value_none) == 0)
    return false;
return string_eq_slow_path(a, b);
```

If either cache is empty, including when both are empty, compare contents.
Equal hashes also require a content check. For example, `"az"` and `"bY"`
collide under the [current string hash](../src/builtin_types/str.cpp).
This test depends on the cache containing only an SMI or `None`.

### Cost of removing the immortal tag

Release builds on macOS AArch64 at `9d2de36c` with the JIT off gave the
following throughput changes relative to stock. Each variant used the
regular object tag for all immortals, tracked lifetime in slab metadata
and kept pointer equality. The hash columns differ only in how they test
for missing hashes.

| Benchmark | No shortcut | Separate hash checks | Hash OR | Interned bit |
|---|---:|---:|---:|---:|
| All 107, geometric mean | −2.24% | −0.76% | −0.27% | −0.46% |
| Global add/delete | −50.04% | −11.88% | −11.56% | −8.50% |
| Python descriptor read | −20.43% | −7.85% | −5.17% | −4.83% |
| Raytrace | −14.43% | −3.58% | −3.06% | −1.12% |
| Richards | −6.75% | −2.67% | −3.09% | −2.06% |
| Cached instance attribute read | −1.14% | −0.79% | +0.61% | +0.59% |

Each build ran `bench_clovervm --benchmark_min_time=2s` once. Throughput
ratios use stock CPU time divided by variant CPU time, with equal weight
per benchmark. The small gap between the two best suite averages is
inconclusive. Four interleaved rounds of focused probes gave these median
times in nanoseconds per operation, where lower is better.

| Probe | Stock | Separate hash checks | Hash OR | Interned bit |
|---|---:|---:|---:|---:|
| Dynamic lookup of the tenth attribute, mixed name lengths | 52.88 | 60.31 | 57.06 | 55.13 |
| Global add/delete | 34.85 | 38.89 | 38.81 | 37.03 |
| Python `!=` on strings with a long common prefix | 4.54 | 4.51 | 4.84 | 5.08 |

The bit was cheaper on repeated name scans. After a pointer mismatch in
`Shape::resolve_present_property`, Clang emitted two byte loads, `and` and
`tbnz` for the bit. Hash OR used two word loads, `cmp`, `b.eq`, `orr` and
`tbz`. It avoids two dependent conditional comparisons at the cost of an
extra branch.

These experiments retained 32-byte allocation granules and the existing
pointer encoding. They isolate the loss of the immortal tag and include
the cost of moving lifetime checks to heap metadata. They leave the effects
of tagged addresses, tighter packing and immediate floats unmeasured.
Measure startup and intern pool population separately before choosing
between eager hashing and the header bit.

## Validation and remaining decisions

1. Unify wrappers and root cells under the existing encoding first.
   Check one-word size, widening, rejected conversions and dereference
   constraints at compile time. Test that internal records and sentinels
   cannot reach Python APIs. Migrate managed fields and update
   [scanner coverage](../tools/cloverlint/scanner_coverage.cpp) to recognize
   every semantic type that can contain a reference, including unions.
2. Remove direct pointer aliases such as [`Shape::get_class`](../src/object_model/shape.h).
   After switching to odd pointers, force relocation of one target shared by
   a tagged field, an owned root and a borrowed native slot. Verify P + 1
   in managed storage and P in the native slot. Check weak repair, native
   nulls, absent optional fields, SMI zero and sentinel handling.
3. Check tag disjointness, SMI overflow, boolean conversion and the full
   truth table. Exercise every exponent and both signs with boundary
   fractions, signed zeros, infinities and distinct NaN payloads.
4. Compare interpreter, compiled and recovered results for identity,
   numeric equality, hashing and container membership. Exercise both
   result shapes at one cache site and cross a boxing boundary in a loop.
5. Decide where lifetime and interning metadata live. Measure pointer-heavy
   code, string comparisons, barrier and collection costs alongside float
   allocations, heap footprint and interpreter throughput before adoption.
