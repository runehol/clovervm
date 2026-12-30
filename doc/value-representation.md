# Value Representation

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Tagged runtime value layout, integer and special encodings, heap pointers, and ABI constraints |
| Owning layers | Runtime values, object layouts, bytecode frames, native boundaries, and the JIT compiler |
| Validated against | `87c32e1` (2026-05-20), heap lifetime at `2453651c` |
| Supersedes | N/A |

This document describes clovervm's runtime `Value` representation. `Value` is
the common currency used by bytecode registers, the accumulator, object slots,
containers, native helpers, inline caches, and compiled code.

The implementation lives primarily in `src/value.h`. This document describes
the architectural contract; local helper types and ownership wrappers are
implementation details unless they affect that contract.

## Goals

- Represent common Python values in one machine word.
- Keep small integer tests and arithmetic cheap.
- Keep heap-pointer tests cheap.
- Distinguish collectible and immortal heap pointers without loading the object
  header.
- Reserve inline sentinels for VM protocols such as missing values and pending
  exception propagation.
- Preserve a representation that native and compiled code can pass in
  registers, guard, materialize, and scan.

## Word Layout

`Value` is currently a 64-bit cell with a 5-bit low tag:

```text
payload-or-pointer-bits ... low tag
XXXXXXXXXXXXXXXXXXXXXXXXXXXXTTTTT
```

The low tag bits are:

```text
bit 4: collectible heap pointer
bit 3: immortal pointer if bit 4 is clear, value identity otherwise
bit 2: boolean special
bits 1-0: other inline special values
```

The address itself carries the tag. Within each 32-byte granule, an
immortal object starts at offset 8, an ordinary collectible at offset 16,
and a collectible with value identity at offset 24.
The allocator chooses the first offset when preparing the slab and preserves
it by advancing in multiples of 32 bytes. The returned pointer already
addresses the object header.

## Tag Table

The important current encodings are:

| Encoding | Meaning |
| --- | --- |
| low bits `00000` | signed small integer, or SMI |
| `0x04` | `False` |
| `0x24` | `True` |
| `0x01` | `None` |
| low 32 bits `0x02` | `not_present`, with optional signed index in high 32 bits |
| `0x03` | `exception_marker` |
| low pointer bits `0x08` | immortal heap pointer |
| low pointer bits `0x10` | ordinary collectible heap pointer |
| low pointer bits `0x18` | collectible value-identity pointer |

Only exact builtin floats use offset 24. Their Python identity is the entire
binary64 payload. Float subclasses use ordinary storage. See
[the decision](decision-log.md#d-0023-use-binary64-bits-for-exact-float-identity).

## Small Integers

SMIs use tag `0`. The signed integer payload is stored in the upper 59 bits:

```text
encoded = int64_value << value_tag_bits
decoded = encoded >> value_tag_bits
```

This makes `is_smi()` a single low-tag mask check. It also lets arithmetic
fast paths test whether either operand is not an SMI by OR-ing the raw words and
checking the low tag bits.

The left-shifted representation is deliberate. For simple arithmetic where both
operands are SMIs, operations such as addition and subtraction can be performed
directly on the encoded machine words with ordinary native integer
instructions. Because both operands have zero low tag bits, the result still has
zero low tag bits if it remains in range. The processor overflow flag then tells
the fast path whether the SMI operation overflowed and must be retried through
the boxed integer path.

The representable SMI range is the signed 59-bit range. Operations that may
overflow this range must leave the SMI fast path and use the appropriate slow
path or boxed integer representation.

## Inline Specials

`None`, booleans, `not_present`, and `exception_marker` are inline values, not
heap objects.

`True` and `False` use the boolean special bit. `True` additionally sets a
payload bit so inline truthiness can be tested cheaply. The first payload bit,
bit 5 or `0x20`, is the truthiness bit for truthy inline values; nonzero SMIs
also have payload bits set, while `False`, integer zero, and `None` do not.

Booleans are shaped like SMIs with the boolean tag bit added. `False` is the SMI
zero encoding plus `value_boolean_tag`; `True` is the SMI one encoding plus
`value_boolean_tag`. Clearing that one tag bit with
`value_boolean_to_integer_mask` promotes booleans to their integer encodings.
This lets equality fast paths compare SMIs and booleans with a single masked
XOR, so `True == 1` and `False == 0` do not need a slow path when neither side
is a collectible pointer.

`None` follows the same inline truthiness convention as a falsy special value:
it is not a boolean and does not promote to an integer, but its payload bits are
clear so inline truthiness checks classify it as falsy.

`not_present` is an internal sentinel used for absent or deleted values in
places such as scopes, object slots, dictionary internals, and optional protocol
state. It can carry a signed 32-bit index in the high 32 bits. Code that only
needs to test the sentinel compares the low 32 bits against the `not_present`
tag, while code that owns the indexed form can recover the high 32-bit value.

`exception_marker` is not a Python exception object. It is a transport sentinel
meaning that VM pending exception state has been set and the caller must follow
the exception propagation protocol.

## Heap Pointers

The pointer bits identify storage without reading the object header.
`Value::storage_class()` distinguishes two pointer classes.

- `CollectiblePtr` covers both collectible encodings. Young allocation and old
  evacuation use separate bump cursors per encoding. Stable copies also
  preserve the original offset. Both encodings participate in barriers and
  tracing.
- `ImmortalPtr` identifies immortal storage. The collector still scans reachable
  immortal owners for outgoing references.

Neither tag encodes a generation. The eight-byte [heap header](heap-object-metadata.md)
carries layout and collector metadata, including the property slot count for
instances and overflow storage.

## Relationship To Object Layouts

A tag identifies the kind of word. [Native layout descriptors](native-layout-descriptors.md)
supply object extents, strong slots, weak repair units and native destruction
hooks. Shapes associate property names with storage locations.

## Bytecode And Frames

The accumulator and frame registers hold raw `Value` cells. Moving a value
between them requires no ownership bookkeeping. At a safepoint, the VM
visits published frame slots and explicitly registered native roots.
See [Tracing and safepoints](architecture.md#tracing-and-safepoints).

## Native Exception Transport

Native VM boundary operations that can fail return `Value`. On success, the
value is the natural result or `Value::None()` for operations with no Python
result. On failure, the native operation sets pending exception state and
returns `Value::exception_marker()`.

Callers must not treat `exception_marker` as ordinary Python data. Functions
that can propagate pending exception state should preserve an explicit fallible
return contract. At native/interpreter boundaries this is usually
`[[nodiscard]] Value`; typed internal helpers may instead return
`Expected<T>`, including non-`Value` payloads such as `Expected<int32_t>`.

Python bytecode does not use `exception_marker` as the user-visible exception
mechanism. Managed Python code uses exception tables and interpreter unwind
state to find handlers, bind active exceptions, reraise, or continue unwinding.
`exception_marker` is the bridge used when native helpers, runtime operations,
or interpreter paths need to report that pending exception state has been set.

See [Exception Transport And Protocols](exception-transport-and-protocols.md)
and [Typed Values, Optional, Expected, And Ownership](typed-handles-and-expected.md).

## JIT Constraints

Future JIT code should preserve the same observable representation:

- compiled code can keep `Value`s in machine registers and spill slots;
- SMI guards should use the low-tag test;
- heap-pointer guards should use the pointer tag bits;
- deoptimization must materialize interpreter frame slots as `Value`s;
- safepoint maps must expose every live `Value` that may hold a heap pointer;
- runtime helper calls must follow the same pending-exception and lifetime
  protocols as interpreter calls.

The JIT may internally reason about unboxed values, but any value that crosses a
runtime boundary, deoptimizes, or becomes visible to the interpreter must be
materializable as a normal `Value`.

## Invariants

- A valid `Value` is either an inline value, an immortal heap pointer, or a
  collectible heap pointer.
- SMI values always have all low tag bits clear.
- Heap pointers never use the inline-special encodings.
- Immortality requires the whole pointer mask to equal `0x08`.
- `exception_marker` is only a control-flow sentinel paired with pending
  exception state.
- `not_present` is an internal absence sentinel, not Python `None`.
- Heap layout metadata, not the `Value` tag, determines where child values live
  inside an object.
- At safepoints, every live heap pointer stored in a frame, object, container,
  inline cache, or compiled spill must be discoverable.
