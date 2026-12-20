# Tagged pointers and immediate floats

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Not started |
| Scope | 64-bit values, float identity and shapes, raw heap pointers, and collector and JIT boundaries |
| Owning layers | Object model owns encoding and identity. The heap owns object addresses and lifetime metadata. The interpreter and JIT implement the same value semantics. |
| Validated against | CloverVM `fc919298` on 2026-12-20 for the existing interfaces |
| Supersedes | N/A. [Value representation](value-representation.md) remains the implemented contract. |

## Decision

Use bit zero to distinguish every heap reference in a `Value` from every
immediate. Use two low bits for self-tagged doubles and four for small
integers. This retains direct tagged integer addition, a single-bit pointer
test and the existing two-test truthiness fast path. Common float results
can travel through ordinary interpreter slots, arguments and containers
without allocation.

There are two costs. An immediate float has identity by bit pattern, which
changes observable Python behavior. A tagged reference and a raw heap
pointer now have different bits. Separate their storage and conversion
contracts before changing the encoding.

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
