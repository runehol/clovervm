# Tagged pointers and immediate floats

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Not started |
| Scope | 64-bit values, float identity and shapes, raw heap pointers, and collector and JIT boundaries |
| Owning layers | Object model owns encoding and identity. The heap owns object addresses and lifetime metadata. The interpreter and JIT implement the same value semantics. |
| Validated against | CloverVM `fc919298` for the existing interfaces and `9d2de36c` for the string equality experiments on 2026-12-20 |
| Supersedes | N/A. [Value representation](value-representation.md) remains the implemented contract. |

## Decision

Use bit zero to distinguish every heap reference in a `Value` from every
immediate. Use two low bits for self-tagged doubles and four for small
integers. This retains direct tagged integer addition, a single-bit pointer
test and the existing two-test truthiness fast path. Common float results
can travel through ordinary interpreter slots, arguments and containers
without allocation.

An immediate float has identity by bit pattern, which
changes observable Python behavior. A tagged reference and a raw heap
pointer now have different bits. Separate their storage and conversion
contracts before changing the encoding. Sharing one heap tag also removes
the shortcut for rejecting unequal interned strings during name lookup.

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

The branch fast path assumes that the caller has excluded VM sentinels.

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
Shape keys that hold raw shape pointers also need their own unambiguous
discriminator and relocation contract.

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

## Separate tagged values from raw heap pointers

Today [Value](../src/object_model/value.h) and
[HeapReferenceSlot](../src/memory/heap_reference_slot.h) rely on the
allocator placing tag bits in the object address. Under this proposal, an
object at `0x1000` appears as `0x1001` in a tagged slot and `0x1000` in a
raw pointer slot. A collector cannot infer the slot format from its contents.
For example, the raw address `0x1000` also encodes the SMI 256.

| Storage | Read a reference | After relocation to address P |
|---|---|---|
| `Value`, `TValue<T>`, tagged roots and members | Test bit 0, then subtract 1 | Write P + 1 |
| Raw heap pointers, heap roots and `MemberHeapPtr<T>` | Use the address directly, respecting nullability | Write P |

- Centralize tagging and untagging at the object-model boundary. Never
  dereference a tagged word as a C++ pointer or alias a tagged cell through
  a raw pointer slot. A null raw pointer is distinct from Python `None`.
- Make the slot format explicit to scanners, including native containers,
  borrowed roots, weak repair, inline caches and JIT metadata. Preserve
  the format on every rewrite. Continue to root and reload across
  safepoints under the [native rooting policy](native-rooting-policies.md).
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

Each cache holds an optional SMI. Read the raw tagged words so a single
mask test can check both for absence. This works because `value_none` is
a single bit that every SMI clears, currently `0x01` and here `0x04`.

```cpp
if (a.raw_value().as.integer == b.raw_value().as.integer)
    return true;
const auto ah = a.extract()->cached_hash.raw_value().as.integer;
const auto bh = b.extract()->cached_hash.raw_value().as.integer;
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

1. Separate tagged and raw slot access under the existing encoding first.
   Force relocation with both kinds of roots and fields referring to one
   object. Check strong updates, weak repair, nulls and sentinel handling.
2. Check tag disjointness, SMI overflow, boolean conversion and the full
   truth table. Exercise every exponent and both signs with boundary
   fractions, signed zeros, infinities and distinct NaN payloads.
3. Compare interpreter, compiled and recovered results for identity,
   numeric equality, hashing and container membership. Exercise both
   result shapes at one cache site and cross a boxing boundary in a loop.
4. Decide where lifetime and interning metadata live. Measure pointer-heavy
   code, string comparisons, barrier and collection costs alongside float
   allocations, heap footprint and interpreter throughput before adoption.
