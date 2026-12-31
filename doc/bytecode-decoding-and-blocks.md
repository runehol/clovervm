# Bytecode Decoding and Block Structure

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Shared bytecode metadata, semantic decoding, lightweight blocks, and compilation-time inline-cache snapshots |
| Owning layers | The bytecode layer owns decoding and bytecode blocks; the shared JIT state layer owns opcode-blind symbolic state tracking; each concrete IR translator owns traversal, CFG construction, opcode semantics, SSA values, and later analysis |
| Validated against | N/A |
| Supersedes | N/A |

## Purpose

Clover bytecode has one producer and several consumers: the interpreter, the
printer, the instruction tracer, and two JITs. The interpreter keeps its direct,
specialized access to encoded bytes. The other consumers share a structured
decoder without requiring the interpreter to use it.

The shared layer consists of `BytecodeInstruction`, `BytecodeBlock`, and
`BytecodeDecoder`.

## Authoritative Opcode Metadata

**Bytecode metadata is the source of truth for instruction layout.**
[`bytecode.def`](../src/bytecode/bytecode.def) declares each opcode's
operand format, control flow, compound role and handler binding.
[`BytecodeInfo`](../src/bytecode/bytecode.h) identifies the supported
widths and selects the layout for each encoding.

The builder, interpreter, disassembler, tracer and JIT must use that
metadata, directly or through the shared decoder. They must never hardcode
operand offsets, calculate instruction lengths independently or assume a
fixed distance to a continuation. See [Bytecode Encoding](bytecode-encoding.md#layout-and-dispatch)
for the layout accessors.

An entry starts at its prefix when present, otherwise at its opcode.
Sequential consumers advance by the head layout's `length()`, which includes
both entries of a compound instruction and any prefixes. Standalone decoding
at a continuation PC uses the continuation's own layout.

## Semantic Instruction Decoding

Standalone decoding accepts a code object and a code-object-relative PC offset.
It does not snapshot or attach inline-cache state, which keeps it suitable for
the printer and instruction tracer.

Decoded instructions distinguish the physical encoded opcode from the semantic
opcode. Compact forms such as `Ldar0` and `Star0` normalize to `Ldar` and `Star`
while preserving their encoded spelling for diagnostics.

Decoded instructions make accumulator and register sources and destinations
explicit. They preserve the distinction between parameters, locals,
temporaries, and the accumulator. Locals with binding semantics are accessed
through local-aware operations; an undefined temporary use is an internal
invariant violation.

Interpreter PCs are globally unique byte pointers. Decoded instructions instead
use offsets within their particular code object. The tracer converts its
interpreter PC to an offset before decoding.

## Compound Operators

JIT consumers see an operator and its `NotImplemented` check as one
semantic instruction. The decoded instruction records the head PC, the
continuation PC and the next PC. The check has no operands, so its entry
occupies one byte in compact form and two bytes when prefixed.

A structural scan skips the embedded continuation. The tracer can decode
it separately at the managed return PC. The continuation carries the same
width as the head, even when only the head has scalable fields.

The [method load protocol](call-argument-temporaries-and-lazy-tracebacks.md#managed-getter-return)
also uses a managed return PC. Its `FinishLoadMethod` continuation carries
a destination register that can determine the width of the whole bundle.
Standalone decoding exposes the continuation's accumulator input and
register-pair destination.

## Inline-Cache Snapshots

`BytecodeDecoder` is compilation-scoped. Its first action is to copy all inline
cache tables, including variable-length cache storage. Every instruction
produced through that decoder refers to the same snapshot, so compilation sees
a coherent view even if it later becomes stale.

The snapshot uses the same cache structures as the code object. Each
instruction has **at most one inline-cache operand**. A compile-time check
enforces this for every opcode, including compound instructions whose format
includes continuation operands.

The [opcode table](../src/bytecode/bytecode.h) derives `cache_operand_index`
from the operand format at compile time. It holds the zero-based position in
the decoded operand list, or `-1` for an instruction without a cache. The
operand itself carries the cache kind and the index into the corresponding
snapshot table. For example, `LoadMethod` has its attribute-read cache at
position 2, before the continuation register. A subsequent
`CallMethodKeyword` has its own keyword-call cache at position 5.

The [typed accessors](../src/bytecode/bytecode_instruction.cpp) use the
encoded opcode to locate the operand and check its kind before indexing the
snapshot. They return `nullptr` for a different kind, a missing cache operand,
or a standalone instruction without a snapshot. Decoded instructions borrow
the snapshot from the decoder and store no separate cache indices.

The current implementation relies on the existing single-threaded cache
mutation policy. Concurrent mutation will require synchronization around the
snapshot, without changing decoder consumers. Snapshot lifetime must also keep
any referenced heap objects valid for the compilation.

## Bytecode Blocks

The decoder performs a lightweight structural scan and returns blocks in
ascending PC-offset order. Instructions are decoded lazily while iterating a
block; the decoder does not retain a fully decoded instruction stream.

The decoder starts blocks at function entry, explicit jump targets,
conditional fallthroughs, instructions following non-fallthrough terminators
and exception handlers. It then discards blocks unreachable from either
function entry or a handler. The ordinary entry is block zero. Distinct
handler blocks appear once each in PC order.

Calls, safepoints, fallible instructions and protected range boundaries do
not by themselves split blocks. After pruning, the decoder maps exception
ranges to half-open spans of instruction indices within each block. Each
span names its handler by final block ID. Earlier exception table entries
take precedence. The successor list describes ordinary control flow.

The decoder assumes well-formed compiler output and checks structural
invariants with debug assertions. Code objects must be nonempty. Jump targets
and handler PCs must land on semantic instruction starts, including the
prefix when present. An operand, the opcode after a prefix and a compound
continuation are all invalid targets.

## JIT Ownership

Bytecode blocks are a frontend convenience rather than a permanent restriction
on the JIT CFG. The initial translator maps each bytecode block to one IR block;
guards and side exits remain instruction-local exits and do not create CFG
blocks. A later lowering may expand one bytecode block into several IR blocks
only when an implemented operation demonstrates that the extra control flow is
required.

The concrete translators described by
[JIT Bytecode State Tracking and Translation](jit-bytecode-state-tracking.md)
visit bytecode blocks in PC order, pre-create their target IR blocks, and create
each block's eager state parameters immediately before walking it. They share
opcode-blind bytecode state tracking without being constrained by a common
translation callback protocol. Complete architectural state crosses bytecode
block boundaries; it is not pruned by an initial liveness pass. This makes
lowering order independent of dominance and permits backedge arguments to be
attached after their target parameters already exist.

`ForIter` forms have the same accumulator destination on both outgoing edges.
`ForPrepRange` forms expose their range registers as read-modify-write. The
decoder therefore does not need general edge-specific value effects.

After lowering, the JIT CFG is authoritative. Any dominance, loop analysis,
optimization, edge-move resolution, or block layout is performed over that CFG,
not over `BytecodeBlock`.
