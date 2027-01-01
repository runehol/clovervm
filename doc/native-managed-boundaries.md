# Native/Managed Boundary Contracts

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Single-stack entry, re-entry, root publication and native return |
| Scope | Contracts for managed-to-native calls and native re-entry into managed execution |
| Owning layers | Managed frames, interpreter, runtime calls, native APIs, exceptions, and root publication |
| Validated against | `5d1800ed` (2026-12-05) for the original dual-stack implementation |
| Supersedes | N/A |

This document defines the contracts for crossing between CloverVM-managed
execution and native C or C++ execution. It intentionally does not specify
particular opcode families, supported fixed arities, helper overloads, or
adapter bytecode layouts. Those are implementation details and may change while
the contracts below remain stable.

The boundary has two directions:

- managed code calls a native implementation;
- native code enters or re-enters managed CloverVM code.

Both directions preserve one managed frame chain, one pending-exception model,
and one root-publication model.

## Core Execution Model

Interpreted Python, generated code and native helpers share the machine
stack. The [native walker](../src/runtime/native_stack.h) follows frame
records and uses return addresses to identify managed frames. Only the
slots selected by a known layout and explicitly registered roots are
visible to collection. Arbitrary native spills may contain untagged data.

## Managed To Native

Python-visible native callables participate in the ordinary managed `Function`
call path. Call adaptation, defaults, argument errors, frame construction, and
return behavior remain owned by the managed call machinery. The native target
is reached through a managed adapter rather than through call-site-specific
knowledge of native implementations.

Before invoking native code, the boundary must:

- leave the managed frame chain in a walkable state;
- ensure every managed value needed across a safepoint is visible through a
  managed root, native handle, explicit root region, or owning native handle;
- pass the active thread context explicitly to VM-native implementations that
  may allocate, raise, re-enter managed code, or otherwise use runtime state.

The native implementation returns through the native result convention:

```text
success:
  return a normal Value (or Value::None() for no Python result)
  leave no pending exception

failure:
  leave pending exception state on ThreadState
  return Value::exception_marker()
```

The managed adapter converts that local native failure convention into ordinary
managed exception propagation. Python-visible callers must not observe
`Value::exception_marker()` as data.

Native code must not use C++ exceptions as Python exception transport. A
fallible native/interpreter boundary reports failure through its return type and
pending exception state.

## Native To Managed

Native code enters managed execution through a boundary adapter that links a
new managed frame to the suspended managed frame. It must use the normal
managed call path rather than duplicating Python argument binding, defaults,
constructor behavior, or exception handling in C++.

The native caller receives the same result convention used by native
implementations:

```text
success:
  return a normal Value
  leave no pending exception

failure:
  return Value::exception_marker()
  preserve the pending exception for the native caller
```

On both normal and exceptional returns, the entry stub restores the
native caller's machine state and the entry scope restores the depth.

The native caller may propagate the marker, handle and clear the pending
exception explicitly, or translate it at another defined boundary. It must not
return a normal result while silently leaving a pending exception.

### Function And Method Entry

Calling a known `Function` and performing Python method lookup are separate
operations:

- function entry receives an already-resolved managed `Function` plus its
  arguments and delegates binding to the managed call path;
- method entry performs Python-visible lookup and receiver binding, then enters
  the resolved callable through the appropriate managed call path.

Keeping those operations separate prevents a low-level function-entry helper
from accumulating attribute, descriptor, or callable-protocol semantics.

### Code-Object Entry

A module or startup `CodeObject` is not thereby a Python-callable `Function`.
Host/runtime startup may use an internal adapter to execute such a code object,
but that adapter must preserve the same stack, rooting, and result
contracts as ordinary native-to-managed entry. The internal adapter does not
make raw code objects public callables.

## Frame Links Across Native Re-entry

`ManagedEntryScope` tracks nested managed calls on each thread. The entry
stub for depth zero supplies the outermost return address. Recursive entry
supplies a distinct address so the walker continues through the native
caller to older managed frames. Only the outermost return ends the walk.

Every intervening native call must preserve the frame chain through to
the outermost entry. The walker reads the previous FP and return PC
through `x29` on AArch64 and `rbp` on x86-64. A library that repurposes
that register can hide suspended Python frames even if it restores the
register on return. Registered handles protect native values, but cannot
recover the missing frames. See the [extension ABI requirement](clover-c-api.md#frame-pointers-and-native-callbacks).

At a safepoint, `StackWalkScope` publishes a live walk for the duration of
collection when the thread has managed activations. The interpreter roots
its accumulator separately and reloads it after collection. A thread with
no managed activation still exposes its native and persistent roots.

## Native Module Initializer Frame

The [loader](../src/import_system/native_extension_loader.cpp) calls the C
initializer directly. It registers the module slot and handle chain head
as borrowed roots for the duration of the call. A Python callback enters
through the usual native entry stub. The loader releases the roots when
the initializer returns and checks its status and pending exception.

## Rooting And Ownership Across The Boundary

`Value` and `TValue<T>` are borrowed handles. A borrowed value held only in an
arbitrary C++ local is not made live merely because its bits happen to be on the
native stack.

A managed value that must survive allocation, a safepoint, or managed re-entry
must be protected by one of the mechanisms owned by that boundary:

- a live slot in the published managed frame chain;
- an explicit VM root region or managed handle slot;
- a stack `StackRoot<T>` reloaded after each safepoint;
- an opaque extension handle governed by the Clover C API.

The choice must match the layer and lifetime. Short-lived VM-native helpers
should not invent persistent extension-handle machinery, and external native
code must not retain borrowed raw VM values beyond the lifetime guaranteed by
its active boundary.

Heap stores performed while crossing the boundary retain, release, trace, or
apply barriers according to the active memory model. Boundary code must use the
ordinary owning store paths rather than bypassing those rules.

## Reentrant Execution

Native code may re-enter managed code, which may call native code again:

```text
managed A -> native f -> managed B -> native g -> managed C
```

A collection in C can walk back through both recursive entries to A.
Each native caller retains responsibility for its registered roots.

The same nesting rule applies to pending exceptions and roots: an inner
boundary may propagate or explicitly handle its own failure, but it must not
corrupt the outer boundary's frame linkage or leave its temporary roots
published after return.

## Layer Ownership

- The call subsystem owns Python argument adaptation and managed `Function`
  entry.
- The interpreter and boundary adapters own transitions between managed frames
  and native execution.
- `ThreadState` owns managed entry depth, safepoint publication, and
  pending exception state for its thread.
- The native module loader owns initializer target lookup, handle lifetime,
  and status validation.
- Runtime object helpers own allocation, heap stores, and object semantics used
  by native implementations.
- The Clover C API owns external extension-handle representation and lifetime;
  VM-internal boundary code should depend only on its public contract.

This separation keeps Python-visible semantics out of boundary adapters and
keeps low-level native call mechanics out of object and module code.

## Required Invariants

- Managed and native calls share a walkable machine stack.
- Every collecting boundary preserves the path to the outermost entry.
- Every native return restores the enclosing entry depth.

- A normal boundary result has no pending exception.
- A failed boundary result is `Value::exception_marker()` with pending exception
  state left intact.
- `Value::exception_marker()` never becomes Python-visible data.
- C++ exceptions are not used for Python exception transport.
- Values live across safepoints are rooted or owned explicitly.
- Completed boundary frames and temporary roots are removed before returning to
  the caller that created them.
- Native-to-managed calls reuse managed call semantics rather than reimplementing
  argument binding or constructor policy.

## Verification

Before the migration the regular Debug suite passed all 2,560 tests and the Release opcode-frame
check passed for the frame changes. All five safepoint fixture regressions
passed with the suite-wide trigger. The broader forced Debug run passed 2,441
tests with no assertion failures. The case or run limits stopped five tests,
and 114 cases were unreached.

Relocation of native references, overflow-chunk address stability, and
safepoint-capable compiled native calls remain separate work.

## Related Documents

- [CloverVM Function Calling Convention](function-calling-convention.md) owns
  managed frame layout and call-window mechanics.
- [Exception Transport And Protocols](exception-transport-and-protocols.md) owns
  managed unwinding and protocol-specific exception behavior.
- [Tracing and safepoints](architecture.md#tracing-and-safepoints) describes
  root discovery and object lifetime.
- [Clover C API](clover-c-api.md) owns the external extension API and opaque
  handle contract.
- [Indirect Native Handles](indirect-native-handles.md) records the
  current handle representation and migration constraints.
