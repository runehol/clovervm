# Single-stack implementation plan

| Field | Value |
|---|---|
| Document type | Implementation plan |
| Status | Draft |
| Implementation | Stage 3 uses native frames for interpreter calls, callbacks, collection, exceptions and AArch64 JIT execution. Unused managed stack storage and probes remain for cleanup. Linux ARM64 still needs CI verification. |
| Scope | Move Python frames onto the native stack on every port, then enable compiled safepoints and direct managed calls |
| Owning layers | Bytecode owns slot encoding. The interpreter owns binding and dispatch. Assembly owns stack transitions. The runtime owns walking and unwinding. The JIT owns compiled frames, maps and recovery. |
| Validated against | [Design at 298bb202](https://github.com/runehol/clovervm/blob/298bb2022c3a2d0de73093b2ebada04256dbc0f7/doc/single-stack-interpreter.md) and [main at 7ed0c540](https://github.com/runehol/clovervm/commit/7ed0c5400b6af1f55ead562030c73b86fcecf644) (2026-12-31) |
| Supersedes | N/A |

**The single-stack migration is complete at the end of stage 3.** At that
point interpreter-only ports and AArch64 JIT builds use the same stack
for Python and C++. Stage 4 expands what compiled code can do.

Use the [design](single-stack-interpreter.md) for the calling convention
and frame diagrams. Check off each item when its checks pass and record
the implementing PR beside it. The stages describe
working repository states. Several changes must switch together even
when their components can be developed and tested separately.

| Stage | Working state | Depends on |
|---|---|---|
| 1. Prepare | Tests and ABI probes cover the existing runtime | [#437](https://github.com/runehol/clovervm/pull/437) and [#438](https://github.com/runehol/clovervm/pull/438), merged |
| 2. Change the layout | New interpreted slots and binding order on the existing managed stack | Stage 1, complete |
| 3. Switch stacks | Native SP owns all frames. GC and exceptions walk the new chain. | Stage 2 and [port verification](#port-verification) |
| 4. Extend the JIT | Compiled frames can survive collection and call other compiled functions | Stage 3 and working PC maps |

## 1. Establish the baseline

The existing two-stack runtime provides the reference behavior for
stage 2. Keep the incremental positional and explicit keyword temporaries
from #437 and #438, including nested calls in keyword values for functions
and methods. See the [baseline results](#baseline-results) for the ABI
evidence, measurements and reproduction commands.

- [x] In [interpreter tests](../tests/test_interpreter.cpp#L9160-L9233), exercise
  `f(a, g(b, h(c, d)), e)` with collection during a later argument.
  Verify evaluation order, identity and receiver binding. Include zero
  arguments, defaults, keywords, expansion and failed binding.
  [PR #357](https://github.com/runehol/clovervm/pull/357) passed Debug
  `all check` and eight focused Release tests.
- [x] Add the [first integration case](single-stack-interpreter.md#first-integration-experiment).
  Interpreted A calls B, a spilling handler in B calls C++, and C++
  calls Python C. Force collection in C. Check the outer values after
  normal return and after an exception crosses back through C++ cleanup.
  [PR #357](https://github.com/runehol/clovervm/pull/357) passed Debug
  `all check` and ten focused Release tests, including both
  [callback cases](../tests/test_interpreter.cpp#L8463-L8555).
- [x] Add an executable [interpreter ABI probe](../tests/interpreter_abi_probe.cpp)
  with [AArch64](../tests/aarch64_interpreter_abi_probe.S) and
  [x86-64](../tests/x86_64_interpreter_abi_probe.S) checkpoints for both
  six-argument transfers. With `preserve_none` active, native AArch64 and
  x86-64 builds run `check_interpreter_abi` before compiling the VM.
  Cross-builds provide the `InterpreterABI` CTest for
  execution on the target. [PR #357](https://github.com/runehol/clovervm/pull/357).
- [x] Enable [frame pointers](../CMakeLists.txt#L20-L29) for project C++
  targets. Allow Clang to omit leaf records on x86-64. Walk from the
  probe's native helper through the opcode and binder on separate calls.
  Require the marker paired with the expected interpreter FP both times.
  [PR #357](https://github.com/runehol/clovervm/pull/357).
- [x] Capture [macOS ARM64 Release assembly](single-stack-macos-arm64.md)
  for a spilling opcode, the native helper and both six-argument
  `musttail` transfers. Identify FP, LR, SP alignment and the thread
  register. [PR #357](https://github.com/runehol/clovervm/pull/357).
- [x] Record [Release interpreter baselines](#release-interpreter-baseline)
  for fixed-arity and adapted calls and recursion. Include code size,
  handler spill sizes and build configuration. [PR #357](https://github.com/runehol/clovervm/pull/357).
- [x] Measure [native callbacks](#native-callback-baseline) and confirm
  all three call paths in separate stack samples.
  [PR #357](https://github.com/runehol/clovervm/pull/357).
- [x] Compare [interpreted and compiled round trips](#jit-round-trip-baseline)
  at 0, 1, 2, 4 and 8 arguments. Verify normal return at every arity.
  [PR #357](https://github.com/runehol/clovervm/pull/357).
- [x] Measure a [failed integer guard](#jit-side-exit-baseline) against
  normal compiled return and both interpreted controls. Check the resume PC.
  [PR #357](https://github.com/runehol/clovervm/pull/357).

**Exit check.** The call and recovery fixtures pass on the managed
stack. The ABI probe and matched Release baselines are in place.
Stage 2 changes slot layout and binding while retaining that stack.

## 2. Change interpreted frame layout and binding

Keep the existing stack allocation while changing the layout. Land all
readers and writers of the new offsets together. The physical machine
call and return switch belongs to stage 3.

[PR #357](https://github.com/runehol/clovervm/pull/357) implements the
frame layout across both tiers. The combined change passed Debug
`all check`, the Release opcode-frame check and nine focused Release
tests covering collection, native re-entry and side exits.

- [x] Split the [six-word header](single-stack-interpreter.md#frame-layout-and-dispatch)
  into two machine slots at and above FP and four fixed slots below it.
  Widen `CodeObject::interpreter_below_fp_slots` to `uint32_t`. Keep the
  16-bit `Enter` operand limited to padded ordinary slots.
- [x] Use [signed FP offsets as bytecode register numbers](single-stack-interpreter.md#bytecode-registers-are-frame-offsets).
  Keep scope indices dense and independent of frame padding and header
  slots. Assign parameter `i` to `2 + i` and local `j` to `-5 - j`.
  Start temporaries at `-5 - n_locals` and allocate downwards.
- [x] Remove `frame_offset_for_register()` and `register_for_frame_offset()`
  and migrate their callers. Emit and decode signed operands directly.
  Keep `p0` and `r0` display names. Verify `Ldar0` and `Star0` both address
  `fp[-5]`.
- [x] Enforce descending temporary ranges in the bytecode builder. Assert
  that every nonempty explicit range fits within allocated temporaries.
  Use `first - i` for reads and writes in codegen, synthetic bytecode,
  bytecode effects and handlers. Test an empty argument window, a method
  pair and the three `DictNextEntry` outputs. Check implicit parameter
  ranges ascend and implicit local ranges descend.
- [x] Test narrow and wide operands at `p125`/+127, `p126`/+128,
  `r123`/−128 and `r124`/−129. Check continuation prefixes and retry PCs.
  Verify that adding a parameter leaves local register numbers unchanged.
- [x] Put each activation's code and saved bytecode PC in its own frame.
  Change call, resume, exception lookup, tracing and caller introspection
  together. Have A call B then C and verify that each return and catch
  uses the right site in A.
- [x] Make the continuation pair unconditional. Update `Enter`, free
  variables, native handles and root scanning. Check zero and 65,534
  ordinary slots, tagged operand repair, truthiness and operator retry.
- [x] Use bytecode register numbers directly as interpreter slot offsets
  in JIT snapshots. With both tiers sharing FP, consume overlapping spill
  sources before restoring the four interpreter slots. Test recovery of a
  single local across a padding clear. Decline compilation if the ordinary
  slots exceed the signed recovery offset range.
- [x] Bind positional, keyword and expanded calls into a zero-based vector.
  Check the [migration cases](single-stack-interpreter.md#frame-layout-dependencies)
  for parameter zero, the dictionary sentinel and implicit receivers.
- [x] Separate outgoing [argument reservation](single-stack-interpreter.md#reserve-after-resolution-before-binding)
  from invocation. Reserve the padded vector after resolution and before
  binding. Verify that zero parameters preserve `caller_low`, reservation
  writes no slots and GC skips argument padding. Derive the callee FP
  after binding succeeds.
- [x] Cache the guarded function and [positional adaptation entry](../src/runtime/call_adaptation.h).
  Tail-call the same binder on misses and hits for functions and methods.
  Check GC repair, reselection after `__call__` invalidation and published
  JIT entry through a warmed cache. Fixed and default binders enter without
  a native frame on macOS ARM64. The full binder may use a native frame
  to allocate the `*args` tuple or `**kwargs` dictionary.
- [x] Pass the caller-owned cache across the first `musttail` for positional
  and explicit keyword calls. Check keyword plan copying, GC repair,
  failed replacement and reuse after JIT publication.
  Keep uncached keyword plans local to the generic handler.
- [x] Select the [expanded entry](function-call-adaptation.md#expanded-call-ic)
  by signature and receiver presence. Validate keyword storage and any
  binding plan before reservation. Test receiver changes on the same
  function, callable instances, plan reuse after errors and cache copies.

**Exit check.** Run the interpreter and AArch64 JIT suites while frames
still live on the managed stack. Compare the same functions across tiers,
including side exits, exceptions and forced collection.

## 3. Move execution and walking to the native stack

Develop the stubs, walker and recovery paths against the same layout.
Exercise the A → B → C++ → C case first. Switch dispatch on a port only
when entry, exit, collection and exception transfer work together.

### Port verification

Before switching a port to native-stack dispatch, confirm that its
[ABI probe](#abi-probe-results) runs with `preserve_none` active.
The Linux ARM64 check can run alongside stub development.

- [ ] Verify `check_interpreter_abi` runs and passes in both Debug and
  Release on the [Ubuntu ARM64 runner](../.github/workflows/cmake-multi-platform.yml#L23-L31)
  added by [#439](https://github.com/runehol/clovervm/pull/439).
  Record the CI run here. Check the build log for the probe itself,
  since the separate automatic JIT entry test exercises a different path.

### 3a. Reserve, enter and return

- [x] List the eight ordinary reservation and binder pairs explicitly in
  the [shared list](../src/runtime/call_reservation.def) for positional,
  keyword and expanded calls. [PR #357](https://github.com/runehol/clovervm/pull/357).
- [x] Verify that two tagged operands survive the first `musttail` in
  the FP and code pointer arguments. Compare optimized opcode and binder
  instructions with a pointer-only control. See the
  [tagged operand probe](#tagged-operand-probe).
- [x] List the three [implicit call pairs](single-stack-interpreter.md#shared-three-register-calling-convention)
  explicitly. Select the fixed, defaults or full binder
  using the cached or freshly resolved adaptation. On the managed stack use
  `prepare_implicit_call` for reservation. Resolve the target, normalize
  zero to three supplied arguments and validate arity. Pack them in
  `x20`, `x21` and `x24` with trailing `not_present`. Pass the resolved
  function in `x23` and the thread in `x25`.
- [x] Save implicit retry or completion state and the caller's bytecode
  continuation before the first `musttail`. Check reflected and unbound
  operators, immediate operands, ternary power, `NotImplemented` retries
  and short-circuit truth tests after collection.
- [x] Check instance, metaclass and class-object getters, exact properties
  and `FinishLoadMethod`. Count `None` as supplied. Keep callable getters
  with a distinct receiver on generic re-entry and `__exit__` on the
  caller's positional window. Verify lookup runs once.
- [x] Decode the two opaque operands with `std::bit_cast<Value>` and count
  supplied arguments from trailing sentinels. Reuse positional binding
  for defaults, `*args` and `**kwargs` without decoding bytecode. Keep
  binding infallible and defer serviced safepoints and Python re-entry
  through transfer. Cover [zero to three arguments](../tests/python/implicit_call_arguments.py).
- [x] Precompute padded `argument_bytes` in `FunctionSignature` at code
  finalization. Pass the resolved function in `x23` and the borrowed cache
  in `x24` on ordinary cached calls. Keep the caller FP in `x21` so each
  binder can recover the caller's code object from `fp[-2]`.
- [x] Generate the target offset of `argument_bytes` and check it against
  the interpreter's `Function` layout. Emit AArch64 and x86-64 reservation
  stubs from the [shared list](single-stack-interpreter.md#a-shared-list-of-reservation-entries).
- [x] Run the production reservation stubs against probe binders for
  [zero to four parameters](#reservation-probe). Check the target, padded
  SP adjustment, argument registers, FP, LR or unused return slot, and
  the implicit destination in `x22` or `r14`.
- [x] Route class bodies and generated calls with fully bound arguments
  through [CallPrepared](single-stack-interpreter.md#prepared-calls) and
  the fixed positional binder on the managed stack.
- [x] Route ordinary and implicit binders through the second `musttail` to
  `op_invoke_function` on the managed stack. Save ordinary continuations
  after binding and recover the new FP from the vector even at zero arity.
- [x] Route keyword construction and iterable helpers, special methods and
  uncached calls through binder entries on the managed stack. Keep temporary
  plans local and exercise failed validation and retry at the same site.
- [x] Move automatic [tiering into `Enter`](single-stack-interpreter.md#tiering-in-enter)
  on the managed stack. Compile after clearing the frame and before the
  poll. Continue interpreting this invocation. Keep the native entry
  adapter at zero budget and retain the published-code lookup in
  `op_invoke_function` until the native call stub takes over.
- [x] Trace the [threshold call and the following call](../tests/test_aarch64_execution.cpp#L2896)
  through one warm keyword cache. Verify publication on the first,
  compiled execution on the second and unchanged binding metadata.
  Check explicit publication, disabled tiering, compilation refusal and
  the initialized frame at the threshold poll under forced collection.
- [x] Initialize `CodeObject::interpreter_call_entry` at finalization on
  both ports. Generate the function and code object offsets. Call the
  executable pointer directly without checking tiering in assembly.
- [x] Implement interpreter entry, return and [caller cleanup](single-stack-interpreter.md#4-return-through-the-saved-machine-address)
  in the production stubs. Enter C++ directly at `op_enter_interpreter`.
  Verify optimized code loads the bytecode pointer once and inlines
  `Enter` without dispatching the initial opcode.
- [x] Link the [native round-trip probe](#native-round-trip-probe) against
  the production assembly. Test zero, odd and even arities, nested calls,
  argument addresses, frame records, markers, results and SP restoration.
- [ ] Test normal returns with return protection enabled where supported.
- [ ] Integrate stack limits and required probing. On reservation failure,
  restore SP and attribute the error to the original PC in `x22`, including
  a wide instruction.
- [x] Switch the forward and reverse cache mappings and direct binder
  selections to reservation labels, including prepared, implicit,
  `AddCallKeyword` and uncached calls. Transfer to `cl_interpreter_call`
  on the second `musttail`. Unwind binding failures with the outgoing
  area still reserved.
- [ ] Check SP restoration and error attribution if entry fails after
  the machine call when stack limits are implemented.
- [x] With live native dispatch, verify the entry and resume polls, saved
  bytecode PC and tagged result. Check that the first traced instruction
  after `Enter` still reports the function entry. Update expectations
  that currently include the initial `Enter` line.

### 3b. Walk, collect and unwind

- [x] Extract [single-frame root scanning](../src/memory/managed_frame_roots.h)
  from managed stack traversal. Preserve slot order and bounds checks.
- [x] Generate [outermost and recursive entry stubs](single-stack-interpreter.md#outermost-and-recursive-vm-entry)
  from one macro per architecture. Reserve the adapter's precomputed
  `argument_bytes` and copy the callable followed by the positional arguments.
  Verify [both return addresses](#native-round-trip-probe) after linking.
- [x] Initialize `ThreadState`'s `uint64_t managed_entry_depth_` to zero.
  Wrap each native-to-managed call in a [`ManagedEntryScope`](single-stack-interpreter.md#outermost-and-recursive-vm-entry).
  Increment on construction and decrement on destruction. Check nested
  callbacks, normal and exceptional exits, ordinary managed calls and
  AArch64 JIT side exits.
- [x] Select the outermost stub at depth zero and the recursive stub
  otherwise in `run_interpreter`. Construct `ManagedEntryScope` before
  calling the selected stub so the depth includes the current activation.
- [x] [Walk native frame records](../src/runtime/native_stack.h) from a
  known interpreter FP and PC or a native helper. Check alignment and forward
  progress. Pair each saved FP with the return PC identifying its caller.
  Cross `cl_recursive_return` and stop at `cl_outermost_return` in the
  [nested callback test](../tests/interpreter_abi_probe.cpp). Check
  [writable roots and padding](../tests/test_native_stack.cpp).
- [x] Route pending exceptions through one search. Count skipped calls
  up to the first applicable handler and pass the count in the accumulator
  register. Check [search depths zero through 511](../tests/test_native_stack.cpp).
- [x] Implement [catch transfer](single-stack-interpreter.md#interpreted-catch-transfer)
  on both ports. Exercise the production stubs with same-frame and deep
  catches, including restoration of the marker and a subsequent normal return.
- [x] Switch the tail call in `propagate_pending_exception`
  from `op_dispatch_catch` to `cl_interpreter_catch`. Verify handler lookup
  and physical transfer together, including cleanup and re-raise.
- [x] Remove the walker's `high` argument, stored upper bound and associated
  checks. Update the tests to retain alignment, forward progress and
  termination at `cl_outermost_return` without supplying a stack ceiling.
- [x] Use one [`StackWalkScope`](single-stack-interpreter.md#publishing-a-suspended-stack)
  in `ThreadState::service_safepoint()` for both interpreter and native polls.
  When `managed_entry_depth_ != 0`, capture the native FP, machine PC and
  lower bound before clearing the active thread-local pointer. Verify in
  Debug and Release that the starting frame stays live until scope exit.
  At depth zero, service the poll without publishing a walk.
- [x] At interpreter polls, root the accumulator with `StackRoot<>` across
  the shared slow path and reload the repaired value afterwards. Preserve
  the bytecode PC for resumption and test callbacks.
- [x] Scan each thread's published walk, skipping idle stacks. Verify that
  native and persistent roots remain visible independently of publication
  and the active thread-local pointer. Check markers after calls, returns
  and catches.
- [x] Allocate callbacks from the current native SP. Exercise both native
  return epilogues, including malformed exception markers. Preserve C++
  cleanup on the way to an outer Python handler.
- [x] Migrate [`Interpreter.native_poll_repairs_native_and_managed_roots`](https://github.com/runehol/clovervm/blob/7ed0c5400b6af1f55ead562030c73b86fcecf644/tests/test_interpreter.cpp#L9035-L9064).
  Force a native poll without a callback. Check the helper's registered
  root and the Python caller's alias after relocation. Repeat with nested
  callbacks and an exception.
- [x] Verify class-body entry, extension initialization, tracing and
  introspection. Module initializers root the head of the handle chunk
  chain directly because they have no interpreted frame.
- [ ] Verify walkability before allowing collection across an opaque
  third-party native boundary. Use platform unwinding or an adapter if needed.
- [ ] Exercise the general stack-limit policy on deep recursion and
  exception cleanup. Revisit the walker's defensive upper-bound check
  when obtaining platform stack limits. Keep recovery-specific checks
  out of compiled entry.
- [ ] On hardware with return protection enabled, test deep exception
  unwinds around 255, 256 and 510 protected returns. Exclude synthetic
  markers from those counts.

### 3c. Preserve the existing JIT capability

- [x] When publishing a compatible compiled version, install its vector
  entry in `CodeObject::interpreter_call_entry` after retaining the version.
  Repeat the managed-stack threshold and explicit publication tests through
  the production call stub.
- [x] Switch AArch64 vector entry and side exits with the interpreter.
  Pass the function in `x20` and up to eight arguments in `x0–x7`.
  Verify the same caller cleanup restores SP after early vector release
  on register entry and after a side exit returns through the interpreter.
  Test two closures sharing code and a side exit at `CopyFreeVars`.
- [x] Express spill sources relative to the destination interpreter FP.
  Preserve the incoming link, restore the continuation pair and resume
  with the marker installed. Keep register-only leaves frameless.
- [x] Use the production frame convention for hand-built test graphs.
  Decide frame setup once during emission after materialization. Remove
  the standalone frame convention and the LR preservation rewrite.
- [ ] Exercise recovery with a compiled spill area larger than the
  interpreter frame and verify that SP is restored after consuming the sources.
- [x] When a side exit changes FP, cover both positive and negative FP
  deltas in the [transition tests](../tests/test_aarch64_transition.cpp).
  Walk the resumed frame and verify the marker selects the interpreter layout.
- [x] Keep managed calls and serviced safepoints out of compiled code
  for this stage. A request during binding leaves tier selection unchanged.
  Verify service on interpreter re-entry after return or side exit.

Activation checks on macOS passed with 3,274 Debug tests, 254 ARM64
Release tests including forced reclamation, 132 ARM64 Release tests with
automatic tiering enabled and 262 x86-64 Release tests under Rosetta.
The Release opcode frame check also passed. Rosetta does not verify CET.

### 3d. Remove the old stack

- [ ] Remove the [reservation probe](#reservation-probe) and
  [nested round-trip probe](#native-round-trip-probe), including their
  C++ and assembly stand-ins. Keep the `preserve_none` checks for register
  assignments, tagged operands, tail transfers and marker walks.
- [ ] Remove managed stack allocation, sentinel and published frontier,
  including `clover_frame_frontier`, `link_native_entry_frame` and
  `restore_native_caller`. Audit remaining publication users for actual
  safepoint and native rooting needs.
- [ ] Once the native-stack paths are in place, review JIT entry, normal
  return and side exit together. Look for shared setup and teardown, redundant
  register moves and state that no longer needs to cross the assembly boundary.
  Compare the generated code and repeat the round-trip and side-exit benchmarks.
- [ ] Replace tests and documentation that assume separate stack storage.
  Repeat the stage 1 fixtures and Release measurements on each port.
- [x] Fuse reservation and binding for narrow fixed-arity `CallPositional`
  sites with zero through four explicit arguments and no inserted receiver.
  Verify argument order, continuation, reverse mapping and fallback for
  wide operands, larger calls and missing defaults on both architectures.
- [ ] Revisit operand decoding in the remaining positional and keyword
  binders. With native SP and FP in place, check which registers are free
  across the first `musttail`. Compare decoding the call again with passing
  the first argument pointer, explicit count and return PC directly. Preserve
  the call site for error reporting and repeat the positional call benchmarks.

**Exit check.** Interpreter-only and JIT-enabled runs pass with no
separate managed stack. A forced collection in the nested callback finds
both interpreted frames. Normal return, catch and side exit all restore
the expected SP. This is the migration milestone.

## 4. Enable compiled safepoints and direct calls

- [ ] Emit reference maps and index machine PCs weakly. Trace each active
  `JitCodeObject` and its source.
- [ ] Implement compiled polling with writable roots and a preserved
  return address. Inspect a straight-line non-allocating leaf for zero
  polls and a looping leaf for backedge polls only.
- [ ] Run the [code lifetime test](single-stack-interpreter.md#verification).
  Replace a suspended version and collect at a compiled safepoint. Check
  that its PC still resolves until the version becomes unreachable.
- [ ] Restore SP from the compiled caller's known frame extent when a
  callee can leave arguments on the stack. Compare a direct register
  return with a return after a side exit at the same call site.
- [ ] Trace each compiled caller’s exact direct targets and enable supported
  direct managed calls with the same `x20` contract. Repeat the nested
  callback case with compiled A. Collect while A is suspended and verify
  that the repaired values survive return.
- [ ] Run the [direct call lifetime test](single-stack-interpreter.md#verification)
  with a replaced target kept alive only by its caller.
- [ ] Side-exit before unsupported raising operations. Verify the
  interpreter executes the operation once and reaches the right handler.

**Exit check.** Each collecting path identifies the exact compiled version
and repairs live values. A raising operation executes once, including
when recovery transfers control to an interpreted handler.

**Deferred work.** Before compiling calls with local handlers, resolve
the [operand representation](single-stack-interpreter.md#deferred-decision-on-call-operands)
and test a handler-only value across a clobbering call. Generated landing
pads and further binder specializations can follow independently.

## Decisions to close before enabling each path

| Needed by | Decision and evidence |
|---|---|
| Stage 3a | Decide how to recover the exact instruction PC after failed entry. Test a wide failing call. |
| Stage 3b | Establish native walkability and cleanup headroom on each ABI. Demonstrate collection across callbacks and an unwind near the stack limit. |
| Stage 4 | Specify synchronization and invalidation during version replacement, and preservation of a frameless caller's live state during a collecting slow path. Test replacement during suspension and collection with live register arguments. |

## Verification for implementation changes

- [ ] Run `ninja -C build-debug all check` for each implementation change.
  Exercise ordinary execution with `CLOVERVM_ENABLE_JIT=OFF` and repeat
  with `CLOVERVM_ENABLE_JIT=ON` on native AArch64.
- [ ] Run forced-reclamation fixtures separately with
  `build-release/tests/test_clovervm`. Run
  `cmake --build build-release --target check_opcode_frames` for dispatch
  and frame changes.
- [ ] Compare matched Release runs using
  `cmake --build build-release --target run_benchmark`. Record regressions
  and assembly differences alongside the relevant checklist item.

## Baseline results

### ABI probe results

The assembly entry saves the real return address in a simulated interpreter
frame and installs a trapping marker in LR or the x86-64 return slot.
Both C++ handlers pass a local spill to a native helper. While each
handler is live, the helper follows its own saved FP and checks the
handler's saved FP and return PC against the interpreter frame and marker.
The probe checks all six argument registers, SP, FP and marker at entry,
after the indirect `musttail` and after the direct `musttail`. The final
stub discards the marker and returns the updated accumulator to C++.

| Platform | Compiler | Probe and live marker walk |
|---|---|---|
| macOS ARM64 | Apple Clang 21 and GCC 16.2 | Passed at `-O0` and `-O3` |
| macOS x86-64 under Rosetta | Apple Clang 21 | Passed at `-O0` and `-O3` |
| Linux x86-64 | Clang 22 on Ubuntu and GCC 16 on Fedora 44 | Passed in [Debug and Release CI at 34f4e5c1](https://github.com/runehol/clovervm/actions/runs/52966891887) |
| Linux ARM64 | Clang | ELF assembly succeeded. [Native execution pending](#port-verification). |

On ARM64 the six arguments occupy `x20–x25`, with the thread last.
SP is 16-byte aligned, LR is in `x30` and the result is in `x0`.
On x86-64 the arguments occupy `r12–r15, rdi, rsi`. At handler entry
`rsp + 8` is 16-byte aligned, the return PC is at `[rsp]` and the
result is in `rax`.

In the [macOS ARM64 capture](single-stack-macos-arm64.md), Release
`op_call_intrinsic1` reserves 32 bytes and spills its dispatch target at
`sp + 8`. Enabling frame pointers links the saved pair at `sp + 16`
without enlarging the frame. With `-O3 -fomit-frame-pointer`, both macOS
Clang targets missed the marker on both calls despite restoring the
registers at the tail transfers. Stage 3 covers nonempty reservations,
unused x86-64 return slots and real callbacks on the native stack.

### Reservation probe

The standalone [ABI probe](../tests/interpreter_abi_probe.cpp) links the
[AArch64](../src/runtime/aarch64_interpreter.S) or
[x86-64](../src/runtime/x86_64_interpreter.S) production stubs to distinct
binder labels in the corresponding architecture’s probe. It models the
function field with the padded byte counts for zero through four parameters
(0, 16, 16, 32, 32). Each label records the incoming state and returns its
own address. On x86-64 the probe seeds the two nonempty reservation slots
with sentinels to detect an unexpected marker copy. It restores the test
stack from FP before returning to the harness.

The original eleven stubs passed on macOS ARM64 with Apple Clang 21 and GCC 16.2
and on macOS x86-64 with Apple Clang 21 under Rosetta. The Linux assembly
was cross-assembled for both targets.

### Native round-trip probe

The [C++ harness](../tests/interpreter_abi_probe.cpp) calls both production
native entry stubs with zero through seven positional arguments. It checks
the callable, argument order, padded extent, initial accumulator and
distinct saved return PCs. Each entry runs a caller, a middle function and
a leaf with different frame extents. The two nested calls cover all
25 combinations of zero through four arguments.
Each nested call uses the production `reserve_fixed` stub with a null cache.
The probe binder fills the reserved slots, saves the caller's continuation
and tail-calls `cl_interpreter_call`. The stand-in function and code object
use tagged addresses and the generated production offsets. The entry pointer
targets `cl_interpreter_enter`.

The [AArch64](../tests/aarch64_interpreter_abi_probe.S) and
[x86-64](../tests/x86_64_interpreter_abi_probe.S) harnesses substitute
the C++ endpoints. They record entry and resume state before a compiler
prologue. The test body checks the marker, argument addresses and values,
and the saved PC pointing to `cl_interpreter_resume`. It tail-calls the
production `cl_interpreter_return`. Both nested calls exercise production caller
cleanup and verify restored FP, SP, continuation and result.

The production native entry paths passed on macOS ARM64 with Apple Clang
in Debug and Release and on macOS x86-64 under Rosetta in Release.
Linux execution and protected returns remain separate checks.

### Tagged operand probe

The [probe opcode](../tests/interpreter_abi_probe.cpp) loads two `Value`s
and uses `std::bit_cast` to pass them in the `Value *` and `CodeObject *`
arguments. The binder converts them back and writes both results to
caller-owned storage. Assembly records the bits at reservation and transfer.
Each slot carries zero, negative and boundary SMIs, `None`, `not_present`
and both heap pointer tags modeled with aligned storage. The probe never
dereferences the transported bits.

On macOS, the probe passed at `-O0` and `-O3` with Apple Clang 21 and
GCC 16 on ARM64 and Apple Clang 21 under Rosetta on x86-64. For each
compiler and target, the optimized opcode and binder disassemblies matched
a control loading and storing a pair of typed pointers directly. On ARM64,
Apple Clang emitted `ldp x8, x24, [x21]` and `mov x21, x8` to load the
operands, then `stp x21, x24, [x23]` to record them. The casts added no
instructions. This is a target ABI observation. The build probe checks
the runtime round trip whenever it runs.

### Release interpreter baseline

**Keep frame pointers enabled.** Across 121 benchmarks the geometric mean
speed change was −0.14% and the median was −0.21%. The interpreter
object's `__TEXT` grew from 277,608 to 279,676 bytes (+0.75%). Use the
**After** column as the baseline when changing binding and dispatch.

On an Apple M4 running macOS, build [d25523b5](https://github.com/runehol/clovervm/commit/d25523b5d491ce6a5f899f7711710fb600150f70)
and the frame-pointer change with Apple Clang 21, Release `-O3`, JIT off.
Run `PYTHON_JIT=0 cmake --build build-release --target run_benchmark`
on each. The full runs used a one-second minimum, before then after.
Repeat the 26 cases selected by a speed change of at least 4% in either
direction or inclusion as a control, reversing build order. CPU affinity
was unavailable. The suite averages exclude the repeat.

Selected CPU times are in µs per benchmark iteration. Positive speed
changes mean faster, calculated as `100 × (before / after − 1)`.
The call cases each run 100,000 loop iterations.

| Benchmark | Before (µs) | After (µs) | Speed change | Repeat |
|---|---:|---:|---:|---:|
| MethodCall | 762.33 | 738.71 | +3.20% | +2.94% |
| FunctionDefaultParameter | 785.05 | 818.91 | −4.14% | +1.73% |
| FunctionKeyword | 995.74 | 1,061.34 | −6.18% | −8.60% |
| FunctionKeywordMixed | 911.43 | 1,071.89 | −14.97% | −15.55% |
| FunctionKeywordDefault | 1,006.00 | 1,061.17 | −5.20% | −5.84% |
| ExpandedCallKeywords3Direct | 960.84 | 1,041.44 | −7.74% | −5.99% |
| FunctionDefaultVarargs | 1,260.52 | 1,187.21 | +6.17% | +4.59% |
| RecursiveFibonacci/25 | 1,755.75 | 1,782.02 | −1.47% | −0.68% |
| Richards | 710.55 | 703.67 | +0.98% | +1.23% |

[FunctionKeywordMixed](../benchmark/function_keyword_mixed.py) calls
`add3(i, c=2, b=3)`. Its warm `CallKeyword` handler reserves 128 bytes
and saves FP/LR at `sp + 112` in both builds. The new prologue adds
`add x29, sp, #112`. The comparison did not isolate the cause of the
slowdown. Code placement remains a hypothesis. Remeasure after the
stage 2 binding changes and the stage 3 call switch.

### Stage 2 positional cache dispatch

Compared with `ffd8ae0e` on macOS ARM64, Release with JIT off. These are
median CPU times over three repetitions of each filtered `run_benchmark`
case with a one-second minimum. Speed change uses the formula above.

| Benchmark | Before (µs) | After (µs) | Speed change |
|---|---:|---:|---:|
| RecursiveFibonacci/25 | 1796.1 | 1868.5 | −3.9% |
| MethodCall/100000 | 813.9 | 841.8 | −3.3% |
| FunctionDefaultParameter/100000 | 798.0 | 709.7 | +12.4% |
| FunctionVarargs/100000 | 1714.4 | 1368.3 | +25.3% |

The fixed-arity path gained an indirect tail transfer. Calls with defaults,
`*args` or `**kwargs` now dispatch directly to specialized binders. These
measurements include operand decoding and code placement, so they cannot
isolate the cost of the branch. Repeat after adding native reservation stubs.

### Stage 2 shared cache pointer and keyword dispatch

Compared with `bdf8aea1` on macOS ARM64 using the same Release settings
and median CPU time as the positional measurements above. The first two
cases exercise positional calls. The remaining cases include the new
keyword dispatch. The comparison measures the combined changes.

| Benchmark | Before (µs) | After (µs) | Speed change |
|---|---:|---:|---:|
| RecursiveFibonacci/25 | 1904.6 | 1896.2 | +0.4% |
| MethodCall/100000 | 801.8 | 810.4 | -1.1% |
| MethodKeywordCall/100000 | 1000.9 | 982.4 | +1.9% |
| FunctionKeyword/100000 | 1023.9 | 1099.5 | -6.9% |
| FunctionKeywordMixed/100000 | 943.3 | 983.7 | -4.1% |
| FunctionKeywordDefault/100000 | 995.9 | 1085.9 | -8.3% |
| FunctionKwargsCapture/100000 | 2264.9 | 2187.0 | +3.6% |

Reading the keyword count from the plan at the point of use kept the
fixed and default keyword handlers frame-free. Repeat these measurements
when revisiting operand decoding in stage 3d.

### Stage 2 active dispatch pointer

Compared with `363c77ef` on macOS ARM64, Release with JIT off. All six
binders now load the active dispatch pointer from `ThreadState`. In the
fixed positional binder, one `ldr x23, [x25, #0x4a8]` replaces the flag
load, table address calculations and conditional selection.

Both comparisons held the shared build lock. The first used median CPU
time over five repetitions per binary with a one-second minimum. The repeat
used three runs per binary with a half-second minimum, reversing the order
of the middle pair. Positive percentages mean higher throughput.

| Benchmark | Before (µs) | After (µs) | Speed change | Repeat |
|---|---:|---:|---:|---:|
| RecursiveFibonacci/25 | 1855.6 | 1847.2 | +0.5% | -0.3% |
| MethodCall/100000 | 805.7 | 834.2 | -3.4% | -1.2% |
| MethodKeywordCall/100000 | 970.0 | 956.4 | +1.4% | 0.0% |
| FunctionKeyword/100000 | 1070.2 | 1078.6 | -0.8% | -1.8% |
| FunctionKeywordMixed/100000 | 987.5 | 984.5 | +0.3% | -0.8% |
| FunctionKeywordDefault/100000 | 1069.6 | 1104.8 | -3.2% | -2.9% |
| FunctionKwargsCapture/100000 | 2198.2 | 2204.4 | -0.3% | +2.4% |

Geometric mean throughput fell 0.8% and 0.7% respectively. Keyword calls
with defaults lost about 3% in both comparisons. The measurements cover
the whole binary and cannot isolate instruction scheduling or placement.

### Stage 2 expanded adaptation entries

Compared with `9217ba4d` on macOS ARM64, Release with JIT off. Each binary
ran under the shared lock for three repetitions with a one-second minimum.
Times are median CPU microseconds per 100,000 calls. Positive changes mean
higher throughput. The last two rows are ordinary call controls.

| ExpandedCall benchmark | Before (µs) | After (µs) | Speed change |
|---|---:|---:|---:|
| Tuple | 2912.6 | 2744.5 | +6.1% |
| Keywords3 | 4469.2 | 4923.4 | -9.2% |
| Mixed | 6455.0 | 6480.0 | -0.4% |
| CollectBoth | 3153.7 | 2863.1 | +10.1% |
| MethodFunction | 3234.5 | 3251.7 | -0.5% |
| Method | 3505.8 | 3518.7 | -0.4% |
| TupleDirect | 895.5 | 882.3 | +1.5% |
| Keywords3Direct | 1048.0 | 1106.4 | -5.3% |

Geometric mean throughput rose 0.8% across the six expanded cases.
`CollectBoth` uses the direct entry, which generated no native frame.
The general entry used 64 bytes of native stack. `Keywords3` lost 9.2%
throughput across the two builds. Its ordinary keyword control also lost
5.3%, so the timings alone cannot isolate the cost of expanded dispatch.

### Native callback baseline

[BM_NativeCallback](../benchmark/bench_native_callback.cpp) runs one
Python loop with 100,000 calls to `target(callback, value)` per batch.
Each target increments the running value once. The harness checks the
warm-up and each timed batch, leaving collection to the VM. Separate stack samples
confirmed direct Python dispatch, `CallIntrinsic2` with a native increment,
and `CallIntrinsic2` with a nested interpreter entry via
`ThreadState::call_clovervm_function`.

On the same M4 with frame pointers enabled and JIT off, the median of
five interleaved Release runs gave the following CPU times.

| Call path | ns per loop step | Million steps/s |
|---|---:|---:|
| Python → Python | 6.65 | 150.47 |
| Python → C++ | 6.78 | 147.55 |
| Python → C++ → Python | 19.35 | 51.67 |

The callback added 12.58 ns per step over the native increment. This
includes re-entry, the Python increment and return. Each measurement also
includes the common loop and one outer VM entry per batch.

```sh
build-release/benchmark/bench_clovervm --benchmark_filter='^BM_NativeCallback/' \
    --benchmark_min_time=1s --benchmark_repetitions=5 \
    --benchmark_enable_random_interleaving=true
```

### JIT round-trip baseline

[BM_JitRoundTrip](../benchmark/bench_jit_round_trip.cpp) keeps the driver
interpreted on AArch64. Each pair uses the same Python source. The
compiled case explicitly publishes the leaf before warm-up. The leaf
returns its last argument, or 42 at arity zero. Every batch checks the
sum of 100,000 results.

Median CPU time per call includes the loop, argument preparation, call,
return and addition in the caller. Compare tiers within a row. Increasing
arity also increases the caller's work. These timings cannot isolate
the entry thunk alone.

| Arguments | Interpreted (ns) | Compiled (ns) | Speed change | Compiled body (bytes) |
|---:|---:|---:|---:|---:|
| 0 | 5.098 | 4.968 | +2.60% | 20 |
| 1 | 6.008 | 5.620 | +6.90% | 16 |
| 2 | 6.282 | 6.064 | +3.60% | 20 |
| 4 | 7.551 | 7.431 | +1.62% | 20 |
| 8 | 9.640 | 9.707 | −0.69% | 20 |

All five compiled bodies reserved zero frame slots. The same Apple M4
Release build had automatic tiering disabled. CPU affinity was unavailable.
Treat the small difference at eight arguments with caution.

For the untimed path check, inspect two calls per case. In both Debug
and Release the interpreted controls entered `target` twice and the
compiled calls resumed at `InPlaceAdd` in `run` without executing target
bytecode. Run the five interleaved timing repetitions with tracing off.

```sh
bin=build-release/benchmark/bench_clovervm
CLOVERVM_BENCHMARK_JIT_TRACE=1 "$bin" --benchmark_filter='^BM_JitRoundTrip/' \
    --benchmark_min_time=1x
"$bin" --benchmark_filter='^BM_JitRoundTrip/' --benchmark_min_time=1s \
    --benchmark_repetitions=5 --benchmark_enable_random_interleaving=true
```

### JIT side-exit baseline

[BM_JitSideExit](../benchmark/bench_jit_round_trip.cpp) uses the same
interpreted loop and `target(x, y)` returning `x + y` in all four cases.
Warm the target with `(40, 2)` before publishing compiled code. Each
batch sums 100,000 results and checks for 4,200,000 or 4,100,000.
Both compiled bodies were 56 bytes with zero frame slots.

| Input | Interpreted (ns/call) | Compiled entry (ns/call) | Compiled minus interpreted |
|---|---:|---:|---:|
| `(40, 2)` | 6.657 | 6.093 | −0.565 ns |
| `(40, True)` | 13.674 | 19.718 | +6.044 ns |

The failed guard cost **6.04 ns per call** over interpreting the same
boolean input. The compiled path went from a 0.56 ns advantage to a
6.04 ns penalty, a 6.61 ns swing using unrounded medians. These are
end-to-end differences including the resumed arithmetic. They do not
isolate the transition executor.

Use the round-trip commands above with `^BM_JitSideExit/` as the filter.
The table reports median CPU time over five interleaved Release runs on
the same M4. After warm-up, Debug and Release traces showed both
interpreted targets starting at `Enter`. Compiled integer calls returned
directly to the caller's `InPlaceAdd`. Compiled boolean calls resumed
at `Add` (bytecode offset 5), skipping `Enter` and `Ldar`.
