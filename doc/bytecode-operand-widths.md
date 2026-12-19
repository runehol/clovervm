# Bytecode Operand Widths

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Not started |
| Scope | Operand encoding, interpreter dispatch, compound continuations, and shared decoding |
| Owning layers | Bytecode metadata and builder own layout and emission. The interpreter owns dispatch and managed returns. The shared decoder owns semantic instruction and block boundaries. |
| Validated against | `f26d4e9f` (2026-12-17) |
| Supersedes | N/A |

## Encoding

Add `Wide16` and `Wide32` prefix opcodes. With no prefix, fields use their
default widths. A prefix selects 16- or 32-bit encodings for the scalable
fields in the entry that follows it. An entry takes at most one prefix. The
opcode following the prefix keeps its existing identity. Ignition uses the
same [prefix and dispatch-bank scheme](https://chromium.googlesource.com/v8/v8/+/HEAD/docs/interpreter/interpreter-ignition.md).

CloverVM currently assigns 228 executable opcode values and one `Invalid`
value, leaving 27 byte values. Of the executable opcodes, 119 carry at least
one register or constant operand. A global width bit would allow only 128 base
opcodes. Prefixes use two of the available byte values.

Registers are signed offsets from the frame pointer. Today
[`encode_reg`](../src/bytecode/code_object.h) narrows the offset to
`int8_t`, which can select the wrong slot past the narrow range. Constants
and inline-cache indices are unsigned, and their allocators reject the 257th
entry. The [heapq tests](../tests/python/heapq_selection.py) already group
cases to stay within the global-read cache limit.

Keep register offsets and branch displacements in `int32_t` across the
builder, interpreter helpers, and decoder. Keep constant and cache indices
in `uint32_t`, with an optional index where absence is meaningful. Compute
the frame-relative offset before choosing a width. Widen native fields and
helper signatures that carry these operands all the way through their
consumers, including frame-offset calculations and the JIT's decoded cache
indices.

The first scalable fields are registers, constants, and cache indices.
Fields with separate limits, including argument counts and native target
indices, need an explicit decision in their own formats and consumers.
Keep specialized immediates such as `Smi8` and the `Enter` slot count at
their declared widths.

## Layout metadata and dispatch

Extend [`bytecode.def`](../src/bytecode/bytecode.def) and
[`BytecodeFormatInfo`](../src/bytecode/bytecode.h). Describe each entry with
its ordered, typed fields. Each field has a default width, signedness
determined by its kind, and a policy that says whether it scales. For a
scalable field, take the larger of its default and the selected width. A
fixed field always uses its declared width.

A compound format describes both the head and the continuation. The same
width applies to both entries, and each entry carries its own prefix in a
wide bundle. Derive the operand offsets, the continuation offset, and the
total bundle length from that layout. At the continuation PC, the metadata
also exposes the continuation's own entry length.

One declaration can expand to the two opcode IDs and bind the corresponding
handler templates. In this sketch the format lists the operands and the
allowed widths, and the row identifies the two entry points.

```cpp
// bytecode.def, sketch
CL_BYTECODE_PAIR(JumpIfTrue, FinishJumpIfTrue, TruthJump, ConditionalJump,
                 ConditionalTruthiness, ConditionalTruthinessContinuation,
                 op_jump_if_true, op_finish_jump_if_true)

// TruthJump format, sketch
head         = { scalable(OperatorCache, 1) };
continuation = { fixed(RelativeJump, 2) };
```

The emitter and shared decoder resolve the format from the opcode and width.
Interpreter handlers resolve it at compile time:

```cpp
template <OperandWidth Width>
static INTERP_CC Value op_jump_if_true(PARAMS)
{
    constexpr auto layout =
        bytecode_info(Bytecode::JumpIfTrue).format_info(Width);
    // Use the layout's constant operand and continuation offsets.
}
```

Generate a dispatch entry for each supported opcode and width, using the
binding to instantiate the handler template. Keep the normal bank indexed
by the byte at `pc`, as in
[`START`](../src/runtime/interpreter.cpp). A prefix handler reads `pc[1]`
and tail-dispatches through the corresponding wide bank, forwarding the
active dispatch argument. Unsupported entries use the unknown-opcode
handler. Keep `pc` at the prefix on entry to the wide handler so the
interpreter, tracer, and JIT snapshots agree on the start PC. The wide form
adds a byte and a dispatch per prefixed entry. The ordinary dispatch lookup
keeps its current shape.

## Emitting a method load

Select the narrowest width that fits **all** scalable operands before writing
any bytes. Registers use signed fit checks and table indices use unsigned
fit checks. A field in the continuation can determine the width of the whole
bundle. Once selected, every scalable field uses that width even when its
value fits in a byte.

```cpp
// Inside CodeObjectBuilder::emit_load_method, sketch.
int32_t base_offset = encode_reg(base_reg);
int32_t pair_offset = encode_reg(pair_reg);
uint32_t cache_index = CL_TRY(allocate_attribute_read_cache());

OperandWidth width = std::max({
    width_for_signed(base_offset),
    width_for_unsigned(name_index),
    width_for_unsigned(cache_index),
    width_for_signed(pair_offset),
});

const auto &info = bytecode_info(Bytecode::LoadMethod);
auto layout = info.format_info(width);
uint32_t start = size();

emit_entry_opcode(source_offset, Bytecode::LoadMethod, width);
emit_signed_le(source_offset, base_offset, layout.head.operand_width(0));
emit_unsigned_le(source_offset, name_index, layout.head.operand_width(1));
emit_unsigned_le(source_offset, cache_index, layout.head.operand_width(2));

assert(size() == start + layout.continuation_offset());
emit_entry_opcode(source_offset, info.continuation_opcode(), width);
emit_signed_le(source_offset, pair_offset, layout.continuation->operand_width(0));
assert(size() == start + layout.length());
```

The builder allocates the full-width cache index and receives the full-width
name index. `emit_entry_opcode` writes the selected prefix, if any, followed
by the opcode. The operand writers emit little-endian bytes through the
existing byte append path so source offsets cover the whole bundle.

For a receiver at `-3`, name index 17, cache index 5, and pair at `-180`,
only the pair offset requires widening:

```text
0  Wide16 LoadMethod        i16(-3) u16(17) u16(5)
8  Wide16 FinishLoadMethod  i16(-180)
12 next instruction
```

The direct path reads the pair offset from the continuation, fills the pair,
and advances past the bundle. A managed descriptor getter instead returns
to byte 8. Its continuation stores the result and advances to byte 12.
Getter call entry uses the computed continuation offset in place of the
fixed `LoadAttr` length in the
[current handler](../src/runtime/interpreter.cpp).

## Conditional jumps and managed returns

Keep branch displacements signed 16-bit in every width. A branch reaches
-32,768 through +32,767 bytes from the end of its displacement. This is a
limit on each branch, independent of the total bytecode size of the function.
The [builder](../src/bytecode/code_object_builder.cpp) already reserves two
bytes and patches them when the label resolves. Keep that checked relocation.
A future long-branch design would need to account for the way growing a
forward branch can move other branches and exception ranges.

For `JumpIfTrue`, only the cache index picks the width. The head and the
continuation read a single displacement stored in the continuation.

| Form | Head | Continuation | Continuation offset | Bundle length |
|---|---|---|---:|---:|
| Default | `JumpIfTrue cache:u8` | `FinishJumpIfTrue disp:i16` | 2 | 5 |
| Wide16 | `Wide16 JumpIfTrue cache:u16` | `Wide16 FinishJumpIfTrue disp:i16` | 4 | 8 |
| Wide32 | `Wide32 JumpIfTrue cache:u32` | `Wide32 FinishJumpIfTrue disp:i16` | 6 | 10 |

The fast path uses the bundle end for fallthrough and adds the signed
displacement to that PC when the branch is taken. The managed truthiness
path passes the continuation offset as the call instruction length. Existing
call entry stores `pc + instr_len` in the callee's frame header before
switching to the callee's PC. On return, dispatch sees the continuation
prefix and selects the matching handler. If result validation fails,
`FinishJumpIfTrue` subtracts the same continuation offset to attribute the
error to the head. Caller-side exception lookup that uses the saved return PC
minus one still lands within the head. Keep the entire bundle within the
same exception-table range.

## Shared decoding and verification

Extend [semantic decoding and block discovery](bytecode-decoding-and-blocks.md)
with a shared header reader that resolves the prefix, base opcode, and layout.
Instruction iteration and block discovery advance by the full bundle length.
The semantic instruction records the head PC at its prefix, the continuation
PC at its prefix, and the next PC after the bundle. Standalone decoding at
the continuation remains available to the tracer. Validate that the embedded
entry has the expected opcode and width. Ordinary branch targets and exception
handlers land on semantic instruction boundaries.

Share branch target calculation between block discovery and full operand
decoding. Use a 64-bit intermediate to check the sum of the next PC and the
signed displacement before narrowing. The JIT consumes the same semantic
opcode and block successors for each width. Its snapshots must resume at
the prefix when the interpreter re-enters a wide instruction.

When implementing, verify the signed boundaries at `-128`, `127`,
`-32768`, and `32767`, the unsigned boundaries at `255` and `65535`,
and the first value outside each range. Exercise a method load widened
solely by its pair register, direct and managed descriptor returns, and a
truthiness result that fails validation after a managed return. Check mixed
widths in the disassembler, interpreter trace, and JIT block discovery,
including forward and backward branches at the signed 16-bit limit. Compare
narrow instruction bytes and hot dispatch code with the current build, and
measure code size and execution time before drawing performance conclusions.
