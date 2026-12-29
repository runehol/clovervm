# Bytecode Encoding

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Operand encoding, interpreter dispatch, compound continuations, and shared decoding |
| Owning layers | Bytecode metadata defines layouts. The builder selects widths and emits bytes. The interpreter owns dispatch and managed returns. The shared decoder owns semantic instruction and block boundaries. |
| Validated against | `0d82651d` (2026-12-29) |
| Supersedes | N/A |

## Encoding

The builder uses the shortest encoding that fits every operand in an
instruction. For example, each occurrence of `2 ** 3` in a module gets its own
operator cache. Sites 1 through 256 can use a one-byte cache index. Site 257
uses `Wide16` to encode index 256. The earlier instructions keep their original
bytes and PCs.

| Form | Entry header | Size of each scalable field |
|---|---|---:|
| Default | opcode | 1 byte |
| Wide16 | `0xff`, opcode | 2 bytes |
| Wide32 | `0xfe`, opcode | 4 bytes |

The opcode keeps its identity across widths. Two reserved prefix values
leave room for more than 128 base opcodes. A prefix applies to one entry.
The entry starts at the prefix, so every operand offset and length includes
that byte. Fields are packed without padding. The
[operand accessors](../src/bytecode/bytecode_operands.h) use unaligned
reads and writes and require a little-endian host.

| Field | Encoding |
|---|---|
| Frame-relative register offset, SMI immediate | Signed, scalable |
| Constant index, inline-cache index, native target index | Unsigned, scalable |
| Counts, argument counts, keyword counts, import level | Unsigned, scalable |
| Relative branch displacement | Signed, fixed 16 bits |
| `Enter` slot count | Unsigned, fixed 16 bits |
| Runtime intrinsic selector | Unsigned, fixed 8 bits |

The [builder](../src/bytecode/code_object_builder.cpp) converts a logical
`RegisterIndex` to a signed frame offset before checking the fit. Offset
−128 fits in a byte, while −129 needs `Wide16`. An unsigned index still
fits at 255. The next boundaries are −32,768 through 32,767 for signed
fields and 65,535 for unsigned fields. `emit_instruction` checks the values
before writing bytes and records the source offset on every byte.

### Limits independent of operand width

- Branches reach −32,768 through +32,767 bytes from the end of the
  instruction. The builder checks backward branches and forward relocations
  against this range. Keeping the displacement fixed lets it patch a target
  without moving other instructions or exception ranges.
- The builder emits `Enter` with a zero placeholder. Finalization patches the
  padded slot count below the frame pointer, including two continuation slots
  when needed. The count must be even and fit in 16 bits, so the maximum is
  65,534. A larger frame or an out-of-range branch raises `SystemError`.
- Function signatures retain 16-bit parameter indices. [Code generation](../src/compiler/codegen.cpp)
  raises `OverflowError` for more than 65,535 parameters. Wide call operands
  can still describe large argument lists.

## Layout and dispatch

The [opcode metadata](bytecode-decoding-and-blocks.md#authoritative-opcode-metadata)
is authoritative for both emission and execution. Each [opcode declaration](../src/bytecode/bytecode.def)
names its format, control flow, compound role and handler.
[`BytecodeInfo`](../src/bytecode/bytecode.h) selects a precomputed
`BytecodeFormatInfo` for the encoded width. Use that layout for operand
kinds, signedness, sizes, offsets and instruction lengths. A compound
instruction bundles a head and a continuation into one semantic instruction.

| From the head PC | Meaning |
|---|---|
| `Layout.entry_length()` | Bytes in the head, up to the managed return PC for a compound instruction |
| `Layout.continuation_offset` | Start of the continuation, or zero for a simple instruction |
| `Layout.length()` | Bytes to the next sequential instruction, including any continuation |

The [interpreter](../src/runtime/interpreter.cpp) generates three dispatch
tables from the same declarations. Each handler takes a compile-time layout
reference as its first template argument. For example, `read_operand<Layout, 0>(pc)`
uses the first field's offset, size and signedness. Handlers sharing a format
can share code without looking up the opcode at runtime.

The default table dispatches on `pc[0]`. A prefix handler selects its wide
table and tail-dispatches on `pc[1]`, keeping `pc` at the prefix and forwarding
the active dispatch table. The next instruction therefore starts in normal
or tracing dispatch again. Each executed prefix costs one extra dispatch.
The Release builds we measured grouped the three sets of entry points by
width. Correctness does not depend on linker placement.

`supports_operand_width` permits a wide form when the bundle has a scalable
operand. A continuation inherits that permission even if it has no operands
of its own. Nested prefixes and prefixed fixed-only instructions such as
`Enter`, `Jump` and `Ldar0` reach the unknown-opcode handler.

## Managed returns

The builder chooses one width for the entire bundle. Both entries carry
their own prefix when wide, because a managed call can return directly to
the continuation. The fast path can skip it by advancing the full length.

### Method load

Suppose the receiver is at frame offset −3, the name index is 17, the
attribute-read cache index is 5 and the destination pair starts at −180.
Only the pair offset needs widening. It lives in the continuation, but it
determines the width of all four operands.

```text
 0  Wide16 LoadMethod        i16(-3) u16(17) u16(5)
 8  Wide16 FinishLoadMethod  i16(-180)
12  next instruction
```

The direct path reads the pair offset from the continuation, fills the pair
and advances to byte 12. A managed descriptor getter returns to byte 8.
`FinishLoadMethod` stores the result with an absent receiver and advances
to the same byte 12.

### Conditional jump

For `JumpIfTrue`, the operator cache index selects the width. Both paths
use the single displacement in the continuation.

| Form | Head | Continuation | Return offset | Bundle length |
|---|---|---|---:|---:|
| Default | `JumpIfTrue cache:u8` | `FinishJumpIfTrue disp:i16` | 2 | 5 |
| Wide16 | `Wide16 JumpIfTrue cache:u16` | `Wide16 FinishJumpIfTrue disp:i16` | 4 | 8 |
| Wide32 | `Wide32 JumpIfTrue cache:u32` | `Wide32 FinishJumpIfTrue disp:i16` | 6 | 10 |

On fallthrough, the fast path advances by the bundle length. It reads and
adds the displacement only when the branch is taken. A managed truthiness
call saves the continuation PC in the callee's frame. From that PC, the
continuation's own length reaches the same bundle end.

If truthiness result validation fails, the continuation subtracts the
width-specific head length to attribute the error to the original jump.
When the callee raises, caller-side exception lookup uses the saved return
PC minus one, which still lies inside the head.

### Binary operator retry

**Register and immediate binary operators must have equal head lengths at
each width.** Both return to `CheckOperatorNotImplemented`. If a method
returns `NotImplemented`, the continuation knows the width but has yet to
recover the original opcode. `binary_operator_pc_for_retry` subtracts the
common head length to find that opcode.

| Form | Register or SMI | Cache index | Head length | Continuation length |
|---|---:|---:|---:|---:|
| Default | 1 | 1 | 3 | 1 |
| Wide16 | 2 | 2 | 6 | 2 |
| Wide32 | 4 | 4 | 10 | 2 |

The two continuation slots hold the operator walk's resume index and the
saved accumulator. The head tells the retry path how to reconstruct the
operands. A register form reads the left operand from the frame and uses
the saved accumulator on the right. An immediate form uses the saved
accumulator on the left and the signed immediate on the right.

This is why SMI fields scale even though codegen selects immediate forms
only for literals satisfying `is_smi8()`. For example, cache index 256
widens both fields of `AddSmi` even when the immediate is 1. Fixing the
immediate at one byte would leave two possible distances from the same
continuation to its head.

Larger integer literals currently use the constant table. A register
destination can require a load followed by a store. Measurements of wider
immediates and a separate `MovConstant` showed gains for some assignments
and arithmetic chains, but inconsistent results for call arguments. The
compiler keeps the same literal selection rule across these contexts.

## Decoding and verification

[Structural scanning](../src/bytecode/bytecode_decoder.cpp) and
[instruction decoding](../src/bytecode/bytecode_instruction.h) use the
same header reader and branch target calculation. They add the signed
displacement to the next PC in 64 bits before narrowing. Ordinary branch
targets and exception handlers must land at semantic instruction starts.
Standalone decoding also accepts the continuation PC for tracing. Debug
assertions check bundle bounds and the continuation's opcode and width.

The [shared decoder](bytecode-decoding-and-blocks.md) exposes the same
semantic opcode at every width. The JIT records the prefix PC in a snapshot
so a side exit can dispatch the complete instruction again. The
[AArch64 execution test](../tests/test_aarch64_execution.cpp) exercises
this with a failed SMI guard on a wide addition and a live temporary.

The [bytecode tests](../tests/test_bytecode.cpp) check signed and unsigned
boundaries, bundle lengths, source offsets and branch relocations. The
[interpreter tests](../tests/test_interpreter.cpp) cover the 257th operator
site, invalid prefix combinations, managed returns and reflected retries.
