# Native/Managed Boundary Contracts

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Partial. Interpreter/native frame links, native return publication, the layout-only initializer frame, derived stack bounds, and bounded AArch64 entry and exit are implemented. Frame-aware scanning remains follow-up work. |
| Scope | Contracts for managed-to-native calls and native re-entry into managed execution |
| Owning layers | Managed frames, interpreter, runtime calls, native APIs, exceptions, and root publication |
| Validated against | `f8507610` (2026-12-05) for the current implementation |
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

CloverVM uses two distinct stack roles:

- the **Clover stack** stores VM-managed frames, registers, call windows, and
  frame metadata;
- the **native machine stack** stores the C++ interpreter implementation,
  runtime helpers, native builtin calls, extension code, and host ABI state.

The interpreter, native implementations, and generated Python code all retain
the native architectural stack. The interpreter accesses Clover frames through
an explicit pointer; generated AArch64 code keeps the current Clover frame in
fixed register `x21`, alongside the fixed `ThreadState *` in `x25`. Native
calls require ABI adaptation and root publication, but no stack switch.

Only VM-controlled frame contents belong on the Clover stack. Arbitrary native
frames contain return addresses, spills, untagged integers, temporary pointers,
and other words that cannot safely be treated as managed `Value` slots.
Conversely, the runtime must not depend on conservative scanning of the native
machine stack to keep managed objects alive.

## Managed To Native

Python-visible native callables participate in the ordinary managed `Function`
call path. Call adaptation, defaults, argument errors, frame construction, and
return behavior remain owned by the managed call machinery. The native target
is reached through a managed adapter rather than through call-site-specific
knowledge of native implementations.

Before invoking native code, the boundary must:

- leave the managed frame chain in a walkable state;
- publish the newest live managed frame for native re-entry;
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

Before returning to native code, the adapter's return opcode must republish
the enclosing FP and code object. The next entry derives its placement from
that pair. This applies to normal and exceptional returns.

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
but that adapter must preserve the same frame-frontier, rooting, and result
contracts as ordinary native-to-managed entry. The internal adapter does not
make raw code objects public callables.

## Frame Links Across Native Re-entry

The interpreter publishes its frame pointer and code object before calling
native code. The entry adapter derives its placement from that pair. The
contiguous reclamation scan covers the suspended frames, and the links
through native-entry adapters give a frame walker each suspended frame's
actual FP and layout.

Publish the actual FP and tagged `CodeObject` reference on `ThreadState` when
the interpreter hands control to native code. An empty publication represents
the sentinel. Interpreter dispatch carries its current FP and code, and
publishes its active frame at a safepoint. If a suspended operation still
needs its accumulator, root the cell it will reload after re-entry.

Use the [callee-owned frame layout](callee-owned-frame-convention.md#interpreter-frame-layout)
to derive the allocation frontier from the anchor.

```text
live frame:  frontier = fp - code->get_interpreter_below_fp_slots()
idle thread: frontier = clover_frame_sentinel()
```

Place a native-entry adapter immediately below that frontier. Store the
published FP and code in the adapter's previous-FP and caller-code header
cells, or link to the sentinel at host entry. Leave the bytecode return PC
empty. `ReturnToNative` and `ReturnExceptionMarkerToNative` read that pair and
republish it before returning through the native call stack. Use the same
rule on the exceptional return path that creates a `SystemError` for a
missing pending exception. A link to the sentinel makes the sentinel the
frontier for the next entry.

A native function can re-enter twice with no interpreter dispatch between
calls. Dictionary insertion, for example, can call managed hashing and then
managed equality. The first adapter's return opcode must republish the
enclosing frame so the second adapter links to it.

A frame-aware scan will start from the active FP and code. Each header
supplies the next pair until the sentinel. The layout selects the initialized
tagged parameter, local, temporary, and continuation-value slots and the
tagged caller-code cell. The bytecode PC is unnecessary for slot selection. The
interpreter still publishes its resume PC and accumulator as safepoint state.
Derive the lower bound for the existing contiguous reclamation scan from the
published frame layout until a frame-aware scanner takes over.

An initial JIT boundary activation logically preserves:

```text
previous boundary activation
managed frame pointer
host values of the fixed JIT context registers
published managed frontier
continuation for the suspended side
```

Its physical encoding is private to the boundary implementation. The activation
remains live until generated execution returns, allowing native code to re-enter
managed execution and later restore the immediately enclosing context rather
than a process-global default. The native stack itself nests normally
throughout.

Completed boundary frames are not traceback history and must not remain live as
roots. Traceback state is recorded separately from the active frame chain.

## Native Module Initializer Frame

Ordinary extension calls reserve their initial handle cells in the native-call
thunk's frame. Module initializers use their own frame with the same handle
layout.

Give the initializer one shared, layout-only `CodeObject` with one tagged
module parameter and eight below-FP handle cells, including the overflow link.
The loader places the frame below the enclosing anchor, writes the module
parameter and header, and initializes the handle cells to `not_present` before
publishing its FP and code object as both the native entry anchor and the
active scan frame. The layout-only frame has no resume PC. The loader calls
the resolved C initializer directly with a native-stack `clover_context` and
module builder. The context uses the frame's handle cells. The resolved C
target stays in the loader's invocation.

```text
Execution
  importing frame -> __import__ -> C++ loader -> initializer frame -> C initializer
    -> native-entry adapter -> Python callback

Frame walk at a poll in the callback
  callback -> native-entry adapter -> initializer frame -> __import__ frame
    -> import hook entry adapter -> importing frame -> older frames -> sentinel
```

On return from the callback, the adapter's return opcode republishes the
initializer frame. When the initializer returns, the loader retires its
layout-only frame, republishes the enclosing pair from its header, and restores
the previous scan record before applying the existing status and
pending-exception checks.

## Rooting And Ownership Across The Boundary

`Value` and `TValue<T>` are borrowed handles. A borrowed value held only in an
arbitrary C++ local is not made live merely because its bits happen to be on the
native stack.

A managed value that must survive allocation, a safepoint, or managed re-entry
must be protected by one of the mechanisms owned by that boundary:

- a live slot in the published managed frame chain;
- an explicit VM root region or managed handle slot;
- an `Owned<...>` native owner where stable retained ownership is appropriate;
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

The managed frames form one walkable chain. Each native-to-managed entry
links to the published frame, and each return republishes the enclosing frame
before native execution resumes.

During JIT bring-up, the corresponding boundary activations also form a strict
stack. `managed A -> native f -> managed B -> native g -> managed C` retains
one native architectural stack while each entry installs, and each return
restores, the fixed JIT context registers, managed frontier, and continuation
belonging to the immediately enclosing activation.

The same nesting rule applies to pending exceptions and roots: an inner
boundary may propagate or explicitly handle its own failure, but it must not
corrupt the outer boundary's frame linkage or leave its temporary roots
published after return.

## Layer Ownership

- The call subsystem owns Python argument adaptation and managed `Function`
  entry.
- The interpreter and boundary adapters own transitions between managed frames
  and native execution.
- `ThreadState` owns the published frame anchor, safepoint publication, and
  pending exception state for its thread.
- The native module loader owns initializer target lookup, frame lifetime, and
  status validation. The boundary code owns frame placement and linkage.
- Runtime object helpers own allocation, heap stores, and object semantics used
  by native implementations.
- The Clover C API owns external extension-handle representation and lifetime;
  VM-internal boundary code should depend only on its public contract.

This separation keeps Python-visible semantics out of boundary adapters and
keeps low-level native call mechanics out of object and module code.

## Required Invariants

- Native C and C++ code executes on the native machine stack.
- Generated managed code also retains the native architectural stack while
  addressing Clover storage through its fixed managed-frame register.
- Only VM-managed frame/register state is stored on the Clover stack.
- Managed values, JIT spills, and outgoing managed call windows are never
  placed on the native stack or discovered there as roots.
- Every managed-to-native transition publishes a walkable live managed frame
  chain before native code can safepoint or re-enter managed execution.
- Every native-to-managed transition links to the enclosing frame or sentinel.
  The return opcode republishes that frame on every native exit path.
- A normal boundary result has no pending exception.
- A failed boundary result is `Value::exception_marker()` with pending exception
  state left intact.
- `Value::exception_marker()` never becomes Python-visible data.
- C++ exceptions are not used for Python exception transport.
- Values live across safepoints are rooted or owned explicitly; the native stack
  is not a managed root source.
- Completed boundary frames and temporary roots are removed before returning to
  the caller that created them.
- Native-to-managed calls reuse managed call semantics rather than reimplementing
  argument binding or constructor policy.

## Implementation Plan

Check off a step after its code and verification are complete.

Verify the initializer frame first using the existing allocation frontier and
contiguous scan. Keep both mechanisms in place during the linkage changes.

- [x] Replace the loader's standalone handle reservation with the shared
  layout-only initializer frame. Publish its derived low address through the
  existing frontier and scan record. Verify the frame's module parameter,
  eight initialized handle cells, and placement below the importing frame.
  Exercise an initializer that creates a handle and re-enters managed code
  at a forced poll. Check that callback allocation leaves the initializer
  slots intact and that reclamation sees the handle. Verify restoration of the
  previous frontier and scan publication on success and failure, and run the
  existing native import status and exception fixtures.
- [x] Make indirect extension handles unconditional. Remove
  `cl_indirect_handles`, the direct bit-cast helpers, and the direct branches
  in handle creation, resolution, extension thunks, and module initialization.
  Remove mode-dependent test branches and update the handle design document.
  Preserve the public C ABI. Verify argument-slot aliases, overflow chunks,
  extension calls, and initializer re-entry under forced reclamation.
- [x] Link native-entry and initializer frames across native re-entry.
  - [x] Publish the actual FP and code at the native crossing so entry has
    the pair it will write into the frame header. Audit intrinsic and extension
    calls and direct interpreter helpers that can call back, including imports.
    Preserve explicitly rooted accumulators where resumption reads the old value.
  - [x] Store the published FP and code in native-entry and initializer headers.
    Use the sentinel at host entry. Keep the existing allocation frontier and
    contiguous scan during the change.
  - [x] Republish the enclosing pair from the header in both native return
    opcode handlers and the exceptional slow path. Restore the frontier from
    the same caller link. The loader republishes the enclosing frame
    when it retires the initializer frame.
  - [x] Verify host entry, nested and successive re-entry, and exceptional
    return with the pending exception preserved. At a forced poll, follow the
    headers from the callback through the initializer to the importing frame.
    Check that the initializer's module and handle slots and the importing
    frame's live local are discoverable.
- [ ] Remove the separately stored allocation frontier and the scan record's
  lowest-slot field once every production reservation has a described frame.
  Derive the bound for contiguous reclamation from the published frame or
  sentinel. Convert bare-slot and native handle region fixtures to use a
  described frame or an explicit root as appropriate. Verify idle publication,
  ordinary extension calls, and AArch64 return and side-exit polls.
  The regular Debug suite and Release opcode-frame check pass. The suite-wide
  every-safepoint run exposed baseline fixture failures and did not complete.
- [ ] Run the required Debug build and checks. Check opcode frame sizes for
  any frame-sensitive interpreter changes.

This plan covers the interpreter transition and its frame linkage. The
frame-aware scanner, relocation of native references, overflow-chunk address
stability, and safepoint-capable compiled native calls have separate
implementation boundaries.

## Deferred Every-Safepoint Fixtures

The following cases failed with every-safepoint triggering enabled by
default on both the derived-bounds slice and its parent, `37365ca2`.
The four host-side fixtures now enable the trigger themselves and pass in the
regular Debug suite.

- [x] Own receivers reused across calls in
  `Interpreter.call_clovervm_method_calls_builtin_repr_methods`.
  Assert dictionary order through the rendered strings.
- [x] Own both reused float receivers in
  `Interpreter.float_objects_have_builtin_class_and_string_methods`.
- [x] Copy the expected hash before re-entry in
  `ThreadState.HashValueCallsDunderHashAndCanonicalizesResult`.
- [x] Keep the result tuple alive across both host equality calls in
  `ThreadState.TestEqualUsesPythonEqualityAndTruthiness`.
- [x] Keep the controlled poll schedule in
  `AArch64Execution.SideExitPollPreservesCallerRootsAndOperatorRetry`
  when the surrounding suite enables the trigger by default.

All five pass with the suite-wide trigger. The broader forced Debug run
passed 2,441 cases with no assertion failures. The 50-second case limit
stopped `calendar_gregorian_cycles`, `heapq_selection`, `search_integer_bounds`,
and `test_base64_module`. The 12-minute run limit stopped `test_base85_module`
with 114 cases still unreached. The regular Debug suite passed all 2,560 tests.

## Related Documents

- [CloverVM Function Calling Convention](function-calling-convention.md) owns
  managed frame layout and call-window mechanics.
- [Exception Transport And Protocols](exception-transport-and-protocols.md) owns
  managed unwinding and protocol-specific exception behavior.
- [Refcounting and Reclamation](refcounting-and-reclamation.md) owns the current
  root-scanning and lifetime model.
- [Clover C API](clover-c-api.md) owns the external extension API and opaque
  handle contract.
- [Indirect Native Handles](indirect-native-handles.md) records the
  current handle representation and migration constraints.
