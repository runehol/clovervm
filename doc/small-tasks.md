# Small Tasks

This is a queue of bounded tasks for times when taking on a major architecture
item is not practical.

Tasks belong here when the intended Python-visible behavior is already clear,
the implementation follows existing repository patterns, and the work can
reasonably land as one focused change. Remove tasks when they are completed or
when they grow into design work; this is a work queue, not a feature history.

See [development priorities](development-priorities.md) for work that spans
the compiler and runtime.

## Focused follow-ups

- **Guard operands after relocation.** Extend [JIT publication coverage](../tests/test_jit_code_object.cpp)
  beyond a tagged string constant. Exercise an emitted guard with a movable
  validity cell, collect between publication and execution, then invalidate
  the repaired cell and verify that the guard exits. This can run at an
  existing interpreter safepoint before entering compiled code.
- **Collectible writes.** Measure `BM_InstanceAttributeCollectibleWrite`
  and `BM_GlobalCollectibleWrite` alongside the matching immediate stores.
  Check how often the owner needs recording and verify that a second
  minor collection finds new stores after remembered-set reset.
- **Recursive container formatting.** Reproduce
  [#180](https://github.com/runehol/clovervm/issues/180) with direct cycles,
  indirect tuple cycles and shared acyclic children. Check the active path
  across a Python callback that collects, including cleanup on exception.
  A saved raw address can go stale during that callback. Settle the guard
  representation before implementing it.

## Bounded, But Larger

### Follow-ups from native constructor work

- **Text/bytes constructor overloads.** Add the encoding/errors forms of
  `bytes(text, encoding, errors)` and `str(data, encoding, errors)`. The
  existing `str.encode` and `bytes.decode` methods cover strict one-shot UTF-8
  and Latin-1. The [callee-owned calling convention](callee-owned-frame-convention.md)
  has landed. The overloads still need a fresh readiness review of constructor
  input and dispatch rules, including measurements of ordinary `str()` calls.
- **Bytes conversion protocols.** Construction from list and tuple inputs,
  including subclasses, currently reads stored elements and accepts exact
  integers in 0–255. Generic iterables and list/tuple subclass iteration
  overrides still need support. Track `__bytes__` dispatch (including
  overrides on bytes subclasses), custom element `__index__`, and general
  buffer inputs as open work.
- **Numeric conversion coverage:** user-defined `__float__` / `__index__`
  conversion remains deferred. Int conversion protocols
  and additional constructor forms need their own semantic sketches too.
- **Correct `sys.maxsize`.** It currently exposes the SMI maximum. Expose
  INT64_MAX on the current 64-bit targets and audit defaults captured at
  definition time (`list.index` and `tuple.index`) and workarounds in
  `operator` and `heapq`. Truthiness length validation already uses the native
  signed 64-bit limit. See the
  [truthiness architecture contract](truthiness-dispatch.md).
- **Builtin helper binding audit.** With [closure cells](closure-cells.md)
  available, audit which private bindings in the builtin implementation module
  could become lexical captures. Record when each binding resolves and what
  rebinding it currently observes. Propose captures only where those semantics
  are preserved.
- **Combined `__new__` / `__init__`:** retain original call arguments and bind
  the two methods independently, then check the returned type and resolve its
  initializer after allocation. General call unpacking/forwarding is now
  available; retaining the original argument containers across allocation and
  independently binding both methods still needs its own readiness sketch.
  Handle initializer replacement during allocation and coordinated default
  method argument rules. See the current
  [constructor limitations](native-subtype-storage.md#constructor-limitations).

Exception allocation and native initializers are already implemented; their old
queue entry has been retired. These follow-ups are tracked here, but need a
readiness sketch before implementation where the owning design is unsettled.

### Non-starred unpacking assignment

Implement assignment targets such as `a, b = value` and `[a, b] = value`,
including nested targets. The parser and AST represent target structure,
codegen lowers unpacking and left-to-right stores, and the interpreter and
runtime consume iterables and raise Python-visible exceptions.

The first slice excludes starred targets. It must consume generic iterables,
detect too few and too many values, and validate each unpack before beginning
its stores. With nested targets, earlier stores can precede a later nested
unpack failure. Support ordinary store targets within the unpacking target,
including attributes and subscripts. Exact tuple/list shortcuts are optional.

Done when parser, structural codegen, and interpreter tests cover tuple and list
target syntax, generic iterators, nested targets, arity failures, and store
ordering. Settle any new iteration or cache contract before implementation.
