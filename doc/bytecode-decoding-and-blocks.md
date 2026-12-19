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

`bytecode.def` is the source of truth for each encoded opcode's operand format,
control-flow behavior, compound-operation role, and length.

There is only one instruction length. For a compound operator it includes the
encoded `CheckOperatorNotImplemented` continuation byte. Sequential consumers
therefore always advance by the opcode's authoritative length; they do not
calculate a second semantic length or add a continuation adjustment.

The continuation opcode retains its own one-byte format. This allows standalone
decoding when the instruction tracer observes a PC that already points at the
continuation.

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

JIT consumers see an operator and its not-implemented continuation as one
semantic instruction. The decoded instruction identifies the operator offset,
the continuation offset, and the next offset after the complete protocol. The
continuation offset is always one byte before the next offset.

Structural scanning never returns the continuation as a separate instruction
when it follows its operator. Standalone decoding directly at the continuation
offset remains valid and produces an ordinary one-byte instruction without a
further continuation.

The proposed [method load protocol](call-argument-temporaries-and-lazy-tracebacks.md#managed-getter-return)
uses the same distinction between sequential decoding and a standalone
continuation PC. Its `FinishLoadMethod` continuation carries a register
operand. The method load's semantic length includes the continuation opcode
and its operand. Standalone decoding at the managed return PC exposes the
continuation's own accumulator input and register-pair destination.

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

Block boundaries are created by:

- function entry;
- explicit jump targets;
- conditional fallthrough;
- encoded instructions following non-fallthrough terminators, so unreachable
  code remains representable;
- exception-handler offsets.

Calls, safepoints, and merely fallible instructions do not split blocks.
Exception-table range starts and ends do not split blocks. Blocks contain no
covering-handler metadata and no exceptional edges.

The decoder explicitly identifies the ordinary entry block, which is block
zero, and each distinct exception-handler block. Handler blocks are reported
once each in PC order.

Malformed structure represents a VM or compiler bug, so the decoder uses
assertions rather than a fallible public API. Code objects must be nonempty, and
jump targets and handler offsets must land on semantic instruction boundaries,
not operands or compound continuations.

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
