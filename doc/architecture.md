# CloverVM Architecture

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Partial |
| Scope | Repository-wide runtime, interpreter, object-model, memory, and JIT architecture |
| Owning layers | All runtime and compiler layers; focused documents own their detailed contracts |
| Validated against | `57c093f2` (2026-08-07). Call adaptation checked against `fc13f0ee` (2026-10-24), generational collection at `b47c67f1`. JIT reference map publication at `308bad6e` (2026-12-27) |
| Supersedes | N/A |

This document is the introductory map for clovervm's architecture. It explains
the major runtime ideas and points to the more detailed design notes where they
exist. It is intentionally not an implementation plan; detailed staging notes
belong in the focused documents linked from each section.

clovervm is a Python VM experiment with a register/accumulator bytecode
interpreter, tagged values, shape-based objects, inline caches, generational copying
collection, and an opt-in AArch64 baseline JIT.

## Design Goals

- Execute a growing Python subset with semantics close to CPython where that is
  practical and valuable.
- Keep the interpreter fast, especially around dispatch, calls, attribute
  access, small integer arithmetic, and common loops.
- Make dynamic-language optimizations explicit through shapes, inline caches,
  and validity cells.
- Expose live interpreter and compiled frame slots at safepoints.
- Keep bytecode, frames, exception state, and safepoint metadata structured so
  optimized native code can eventually deoptimize back into the interpreter.
- Preserve a clear distinction between Python-visible semantics and internal
  storage strategies.

## Execution Pipeline

```text
Python-like source
  -> tokenizer / parser
  -> AST
  -> bytecode compiler
  -> code object
  -> interpreter or optional JIT tier
  -> runtime objects
```

The parser owns syntax shape. The bytecode compiler owns name binding, scope
layout, constants, control-flow lowering, and register assignment. Code objects
carry the executable bytecode and metadata needed by the interpreter, exception
handling, debugging, and compiled code. The interpreter owns bytecode execution
and dispatch shape. The baseline JIT consumes bytecode and inline-cache
feedback, then returns to canonical interpreter state on side exits. The object
model owns attribute lookup, class behavior, shapes, and storage layout.

## Value Representation

`Value` is the universal runtime word. Bytecode registers, the accumulator,
object slots, container entries, native helpers, inline caches, and baseline
compiled boundaries all traffic in `Value`.

The current representation is a 64-bit tagged cell. Small integers are stored
inline as signed 59-bit SMIs. Booleans, `None`, `not_present`, and
`exception_marker` are inline special values. Heap objects are represented as
tagged pointers. Distinct tags identify collectible and immortal storage
without loading the object header.

Detailed docs:

- [Value Representation](value-representation.md)
- [Heap Object Metadata](heap-object-metadata.md)
- [Heap Slab Allocation and Reuse](heap-slab-allocation-and-reuse.md)

## Bytecode And Calling

clovervm uses V8-inspired register/accumulator bytecode. The accumulator carries
most expression results, while registers hold locals, temporaries, and arguments.

Each managed callee receives bound arguments in its own frame on the Clover
stack. The interpreter and JIT share the managed frame convention and use the
native machine stack for native calls.

Detailed docs:

- [Bytecode Encoding](bytecode-encoding.md)
- [Bytecode Decoding and Block Structure](bytecode-decoding-and-blocks.md)
- [CloverVM Function Calling Convention](function-calling-convention.md)
- [Callee-Owned Frames and Calling Convention](callee-owned-frame-convention.md)
- [Function Call Adaptation](function-call-adaptation.md)
- [Native/Managed Boundaries](native-managed-boundaries.md)
- [Constructor Thunks](constructor-thunks.md)

## Interpreter

The current interpreter is a direct bytecode executor with performance-sensitive
opcode handlers. Its dispatch loop uses Clang `musttail` to keep handler-to-
handler transfers as fixed-signature tail calls. This avoids one huge
switch-based interpreter function, which compilers tend to struggle to register
allocate well. The fixed handler argument list effectively tells the compiler
that the interpreter state should stay in the same machine registers across
opcode dispatch.

## Object Model, Shapes, And Layouts

The straightforward representation for objects in dynamic languages is an
instance dictionary: attributes live in a hash table, and every attribute access
looks up a string key. That is flexible, but it is not the shape of a fast
common-case object access.

clovervm instead tries to get the common case closer to a statically typed
object layout: attributes live in fixed slots on the object, so a successful
lookup can become a direct slot access. The lookup metadata is split from the
storage. Per-instance storage lives in the object as inline or overflow slots;
the mapping from attribute names to those slots lives in the object's shape.

Shapes are shared by many instances with the same attribute layout. Once an
access site has seen a receiver shape, it can remember the resolved slot index
and turn the common read or write into a shape check followed by direct storage
access. Shape transitions handle structural mutations such as adding or deleting
attributes. More complex lookups, especially those involving classes,
inheritance, or descriptors, add validity cells to guard the assumptions that a
shape check alone cannot express.

Detailed docs:

- [Object Model](object-model.md)
- [Descriptor Execution](descriptor-execution.md)
- [Builtin Object Model](builtin-object-model.md)
- [Module Global Namespace Design](module-global-namespace-design.md)

## Inline Caches And Validity Cells

Inline caches are the mechanism that turns repeated dynamic operations into the
fast paths described above. They are used where possible for attribute reads,
attribute writes and deletes, method calls, function calls, constructor calls,
and common subscript operations.

Simple object-slot accesses can often be guarded by receiver shape alone.
Inherited lookups, method calls, constructor paths, and other operations that
depend on mutable class or namespace state also need validity cells.

A validity cell represents an assumption about mutable runtime state. Optimized
code should not trust mutable structures directly; it should trust assumptions
represented by validity cells. Mutating the world invalidates the relevant
cells. This mechanism is shared by interpreter inline caches and compiled
guards.

Detailed docs:

- [Object Model](object-model.md), especially "Inline Caches and Lookup
  Validity Cells"

## Tracing And Safepoints

Each thread allocates movable objects in a nursery. The VM shares an old
heap for survivors. Code objects, JIT code objects, shapes and handle chunks
use stable storage. Immortal objects can also hold collectible references.

Slab acquisitions charge separate nursery and stable budgets. At a committed
safepoint the [collection policy](../src/gc/collection_policy.cpp) combines
pressure and explicit requests. Stable pressure or a full request selects a
full collection. Nursery pressure normally selects a minor, then a full
collection after eight minors. An explicit minor alone always selects a minor.

The [VM](../src/runtime/virtual_machine.cpp) publishes writable roots in
managed frames, thread state, native handles and persistent cells. Reload
movable references through a [root](native-rooting-policies.md) after a
safepoint. A live owner keeps its children alive but cannot repair a raw
pointer copied onto the native stack.

- A minor scans roots and remembered owners, including records retained
  after thread exit. It promotes surviving young objects into the existing
  old heap. [Write barriers](generational-write-barriers.md) record owners
  before stores so the collector can find young references without tracing
  the entire old graph.
- A full collection traces from roots, copies young and old survivors into
  a fresh old heap and sweeps stable storage. It can reclaim old cycles
  that a minor leaves in place.

Both paths repair weak references after strong tracing and before source
storage is reused. Inline-cache entries and shape transitions are strong.
See the [implementation notes](generational-copying-gc-implementation.md)
and [minor collection tests](../tests/test_gc_minor_collection.cpp).

Detailed docs:

- [Roots and members](typed-handles-and-expected.md#ownership)
- [Heap Slab Allocation and Reuse](heap-slab-allocation-and-reuse.md)
- [Generational Copying GC Design Notes](generational-copying-gc.md)
- [CPython Limited API Stable Wrappers](cpython-limited-api-stable-wrappers.md)

## Exceptions And Control Flow

Managed Python code uses exception tables and interpreter unwind state for
handler lookup, active exception binding, reraise, and continued unwinding.
Native VM helpers report failures by setting pending exception state and
returning `Value::exception_marker()`, which acts as a bridge back into the
managed unwind machinery rather than as Python-visible data.

Control-flow features such as `try`/`except`, `raise`, `for` iteration,
iterator exhaustion, and eventual traceback construction should share one
coherent exception model. The same metadata is used by compiled code when
reconstructing interpreter-visible frames during side exits and must remain
suitable for future compiled exception unwinding.

Detailed docs:

- [Exception Transport And Protocols](exception-transport-and-protocols.md)

## Containers, Namespaces, And Mappings

Python dictionaries, object attribute storage, globals, locals, module storage,
and mapping views are related but not interchangeable. The architecture should
preserve Python-visible mapping behavior while allowing optimized internal
string-keyed tables, shape slots, and namespace-specific storage.

Detailed docs:

- [Dictionaries](dictionaries.md)
- [Module Global Namespace Design](module-global-namespace-design.md)
- [Object Model](object-model.md)
- [Slice Support](slice-support-design.md)
- [Specialized list storage design](specialized-list-storage.md) (speculative,
  not accepted)

## JIT Compiler

The opt-in AArch64 baseline JIT consumes bytecode, frame metadata, inline-cache
feedback, shapes, validity cells, and runtime helper conventions. It lowers a
structural bytecode CFG into SSA Core IR, performs focused optimizations,
and lowers side exits to MachineSSA. The [register allocator](jit-register-allocation.md)
publishes occurrence locations and parallel transfers. The
[materializer](jit-register-allocation-materialization.md) lowers those
transfers to explicit copies in the Machine graph. The AArch64 emitter
uses that graph and the occurrence locations to generate native code and
bind inputs for side-exit recovery.

Current runtime tiering is synchronous and deliberately narrow. It supports
selected integer operations, comparisons, loops, executable shape and validity
guards, and non-raising trusted-handler calls. Unsupported or failed
speculation exits to the interpreter. General compiled safepoints, Python and
JIT-to-JIT calls, exception-table dispatch, broad object access, and unboxed
numeric optimization remain active work.

Compiled guards use the same shape and validity-cell model as interpreter
inline caches. Replayable operations exit before taking an exception and retry
the bytecode in the interpreter; general compiled exception unwinding is not
yet implemented. Safepoint-capable runtime calls will require explicit root
publication while retaining the native architectural stack.

Detailed docs:

- [JIT Compiler and IR](jit-compiler-and-ir.md)
- [JIT Register Allocation](jit-register-allocation.md)
- [JIT Register Allocation Materialization](jit-register-allocation-materialization.md)
- [Precise Reference Maps for Compiled Frames](jit-reference-maps.md)
- [JIT Transition Programs](jit-transition-program.md)
- [Trusted Handler Declarations](trusted-handler-declarations.md)
- [Semantic IR and Specialization](jit-semantic-ir-and-specialization.md)
- [Semantic IR Virtual Representations](jit-semantic-ir-virtual-representations.md)
- [Optimization Ideas](optimization-ideas.md)
- [Exception Transport And Protocols](exception-transport-and-protocols.md),
  especially "JIT Direction"
- [Tracing and safepoints](#tracing-and-safepoints)

## Core Invariants

- Every `Value` is an immediate, a tagged heap pointer, or a documented
  sentinel.
- Shape slot indexes are meaningful only under the matching shape assumption.
- Mutations that can affect lookup semantics must invalidate dependent validity
  cells.
- Every managed heap reference must be visible to its layout scanner with
  the correct strength.
- The Clover stack contains only VM-managed frame/register state; native C++
  frames live on the native stack.
- At every safepoint, live roots must be discoverable and rewritable.
- Bytecode and frame metadata must remain sufficient for exceptions, debugging,
  and future deoptimization.

## Open Design Questions

- Long-term adaptive and asynchronous JIT tiering strategy.
- Root publication and resumption across safepoints in generated code.
- Python C API compatibility scope.
- Descriptor, metaclass, and import/module completeness.
- Concurrency and no-GIL direction.
