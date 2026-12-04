# Callee-Owned Interpreter Frames Implementation Plan

This checklist implements the interpreter portion of the
[callee-owned frame design](callee-owned-frame-convention.md). Keep the current
contiguous root scan throughout. Native boundary records for a frame-aware
walker and a new compiled calling convention are follow-up work.

## 1. Move interpreted entry polling to Enter

- [x] Add the poll to `op_enter`. Clear the slots, advance the PC past
  `Enter`, then check for a pending safepoint, including for `Enter #0`.
  Use the existing committed safepoint path to publish the callee FP, code
  object, and live accumulator. Resume with the published accumulator.
- [x] Remove call-site entry polls on edges that dispatch to interpreted
  `Enter`. Audit ordinary, method, and expanded calls, plus implicit calls
  from attribute access, operators, truthiness, and argument expansion.
  Keep polls on returns and on paths that bypass fresh interpreted entry.
- [x] Force a pending poll at a known callee entry with the existing safepoint
  test hook. Check that the first callee publication resumes just after
  `Enter`, and that its local and temporary slots already contain
  `Value::not_present()`. Include an entry whose clear count is zero.
- [x] In that callback, use the production root collector to check a heap
  argument, a caller-only live temporary, and the live entry accumulator.
  Use values with no extra owner or root that could mask missed coverage.
  Run the existing published-accumulator rewrite and native re-entry tests.

## 2. Separate argument sources from parameter destinations

Keep the current overlapping frame layout for this slice. Argument sources
and parameter destinations become explicit in the binder even where they
still refer to the same physical slots.

- [x] Read supplied values from the caller's argument registers or expanded
  transport. Pass parameter destinations separately. Build `*args` and
  `**kwargs` from the caller's sources and keep the prepared references
  alive through transfer.
- [x] Preserve the existing write order and receiver handling wherever
  sources and destinations alias. The exact-arity path continues to reuse
  the existing argument slots in this slice.
- [x] Prepare collectors and binding caches before writing interpreted
  parameters and headers. Expanded-call misses now build the cache entry before
  applying the binding plan. Once an interpreted target is selected, any
  requested safepoint waits until `Enter` on successful entry. Binding failure
  propagates at the caller callsite. Tier selection stays gated until the
  compiled-entry work in slice 3.
- [x] Verify cache hits and misses, defaults, explicit and expanded keywords,
  receiver insertion, and positional-only and keyword-only parameters. Check
  collector freshness, binding error precedence, and callback order.

### Compact continuation scratch while frames overlap

- [x] On `NotImplemented`, look back at the original operator opcode to
  recover the dispatch table and decode register or immediate operands.
  Resume the existing walk using the saved retry index and accumulator
  operand.
- [x] Use two values in the existing scratch. Retry stores its index and
  accumulator operand. Truthiness stores its result kind and saves the
  original receiver only for conditional jumps.
- [x] Start binary, ternary, and truthiness call arguments at
  `prefix_reg - 2`. Drop the padding writes and stop the retry safepoint
  scan at `prefix_reg - 1`.
- [x] Run the focused retry and truthiness tests, full Debug checks, and the
  Release opcode-frame checker. Confirm in AArch64 Release assembly that
  `enter_truthiness_function` reads the receiver through the accumulator
  reference and receives `saved_receiver` in `x7`. Three Debug tests were
  skipped with runtime JIT tiering disabled.
- [x] Benchmark the scratch compaction against the committed lookback with
  the full Release suite and alternating Fibonacci and item-call repeats.
  This comparison predates the removal of the duplicate truthiness argument.

## 3. Make interpreter frames disjoint and add the exact-arity copy

- [x] Give every interpreted frame one fixed extent derived from FP and
  `CodeObject`. Account for padded parameters, the four header slots,
  padded locals and temporaries, and the optional two continuation slots.
  Preserve parameter order and FP-relative register offsets. Make the
  `Enter` clear count cover the full extent below FP.
- [x] Compute the callee FP from the caller's low address and the callee's
  padded parameter count. Bind directly into callee parameter slots and
  initialize the header below the caller. In the same change, make exact-arity
  calls copy each argument from the caller's source slot into the callee's
  parameter slot. Keep the cache-hit copy allocation-free. Convert generic
  calls, cache misses, keywords, expanded calls, and receiver forms. Remove
  in-place argument shifting where direct binding replaces it.
- [x] Convert internal code-object and class-body entry, the synthetic
  native-to-interpreter adapter, and implicit calls from attribute access,
  operators, truthiness, and argument expansion. Audit remaining uses of
  outgoing argument bases for frame placement and scratch below the
  caller's fixed extent.
- [x] Move the two-value retry and truthiness payload from overlapping
  scratch to the fixed caller slots. Retain saved values until overwritten
  or frame exit.
- [x] Restore the caller on normal return and exception unwind using the
  saved continuation. Keep the native adapter's return protocol and verify
  both native exit paths. Use the full active frame extent, including its
  continuation slots, for the contiguous scan bound and when placing a
  re-entered frame. Remove the old PC-dependent continuation bounds once
  their scratch users are gone.
- [x] Gate compiled entry before JIT selection, including for published
  code. Verify a prepublished target still executes interpreted `Enter`.
- [x] Restore interpreter-to-JIT entry in the bounded slice below.

## 4. Verify the complete interpreter change

- [x] At a forced callee safepoint, check that the callee's exclusive upper
  address equals the caller's lower address and that the published scan
  bound covers the callee's entire frame. Check the production root set for
  callee parameters, caller-only temporaries, and live continuation operands.
  Include odd parameter arity, a zero-argument callee, and a call during
  evaluation of an outer argument list.
- [x] Verify frame shape at a branch join after taking or skipping a call.
  Both paths reach the same probe callee with the same caller FP and return
  PC. The frames are adjacent, and the production root scan finds the live
  caller-only list on both paths.
- [x] Exercise a second operator candidate after `NotImplemented`, ternary
  `pow`, and truthiness through both `__bool__` and `__len__`. Force
  reclamation at callee entry and caller continuation. For native re-entry,
  verify suspended caller values and live extension handles through normal
  and exceptional return using the existing root scan.
- [x] Run Debug checks and the Release opcode-frame checker under the shared
  build lock for the disjoint-frame switch. Debug passed 2,544 tests and
  skipped 15 compiled-entry or tiering tests. The strict Release frame
  checker passed all 106 required handlers.
- [x] Compare matched Release runs for fixed-arity, recursive, method,
  keyword, and expanded calls. Run alternating before/after repeats
  for recursive Fibonacci.
- [x] Precompute both interpreter frame sizes in `CodeObject`. Copy
  positional arguments starting at `caller_low - 1` and remove the
  first-free argument offset. Release assembly uses two size loads and
  two subtractions to find the new FP. Alternating recursive Fibonacci
  runs improved from 1.810 ms to 1.759 ms median CPU time. The strict
  Release frame checker and full Debug checks passed.
- [x] Pass operator operands by value. Write fixed parameters directly into
  callee slots and build any `*args` tuple from the remaining operands.
  Pass descriptor fallback operands directly into the native entry adapter.
- [x] Measure peak managed stack use separately from call latency. With JIT
  off, force every safepoint and record the maximum distance from the managed
  stack sentinel to the published lowest live slot. On `5a0470ef` and
  `acac55d4`, respectively, recursive Fibonacci at 25 peaked at 1,792 and
  2,624 bytes. A nested `list.sort(key=...)` probe with five key callbacks
  peaked at 3,008 and 3,792 bytes. Two runs per build agreed.

## 5. Restore interpreter-to-JIT entry

Start with already-published AArch64 bodies that use at most eight logical
parameters and have zero managed spills. The interpreter binds the arguments
and sets up the disjoint frame. The existing arity thunk loads the arguments
from its canonical parameter slots. Python calls reached in compiled code
continue to exit to the interpreter at the call bytecode.

```text
commit the callee parameter slots and header
if a safepoint is pending or the published body is ineligible:
    dispatch to interpreted Enter
otherwise:
    tail-dispatch to the existing arity thunk with the callee FP
```

- [x] In `invoke_function_at_new_fp`, reuse the published-code lookup and
  the thunk stored on `JitCodeObject`. Check the arity, the managed spill
  extent, and the pending safepoint flag. Do not compile or consume tiering
  budget in this first slice.
- [x] On a normal compiled return, preserve the existing header-based
  restoration of the caller FP, code object, and return PC. On a side exit,
  use the existing snapshot to recover the current callee in place. Clear
  the ordinary below-FP alignment padding and fixed continuation slots,
  which the snapshot does not include, before re-entry can publish the
  frame to the contiguous root scan. Preserve the caller's continuation
  state. Parameter padding is already cleared during frame setup.
- [x] Exercise actual compiled entry and normal return at arities 0 through
  8. Verify interpreted fallback with a pending entry safepoint, a
  published body requiring spills, and nine parameters. The existing
  allocator cannot compile stack-passed parameters, so the nine-parameter
  case must stay out of compilation as well as compiled entry.
- [x] Force a side exit, then poll immediately on interpreter re-entry.
  Verify the callee's accumulator, PC, live slots, and full scan bound, plus
  a caller-only object and a pending caller continuation. Exercise a
  recovered Python-call bytecode and an exception that unwinds to the
  caller. Passed all 65 focused AArch64 and transition tests, 2,562 Debug
  tests, 2,545 Release tests, and 106 strict Release opcode-frame checks.

Automatic tiering, general managed spill placement, stack-passed compiled
parameters, and direct JIT-to-JIT calls remain follow-up work.
