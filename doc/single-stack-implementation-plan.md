# Single-stack implementation plan

| Field | Value |
|---|---|
| Document type | Implementation plan |
| Status | Draft |
| Implementation | Partial. Stage 1 regression tests complete. ABI investigation in progress. |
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
| 2. Change the layout | New interpreted slots and binding order on the existing managed stack | Layout and call tests from stage 1 |
| 3. Switch stacks | Native SP owns all frames. GC and exceptions walk the new chain. | Stage 2 and port probes |
| 4. Extend the JIT | Compiled frames can survive collection and call other compiled functions | Stage 3 and working PC maps |

## 1. Establish the baseline

Start by extending the call and recovery tests while the existing
runtime still supplies the expected behavior. Keep the incremental
positional and explicit keyword temporaries from #437 and #438.
Include a nested call in a keyword value for both functions and methods.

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
  with [assembly checkpoints](../tests/interpreter_abi_probe.S) for both
  six-argument transfers. With `preserve_none` active, native AArch64 and
  x86-64 builds run `check_interpreter_abi` before compiling the VM.
  Cross-builds provide the `InterpreterABI` CTest for
  execution on the target. [PR #357](https://github.com/runehol/clovervm/pull/357).
- [ ] Capture Release assembly for a spilling handler, a native helper
  call and both six-argument `musttail` transfers on each target ABI.
  Identify the live FP, return slot, stack alignment and thread register
  at each transfer. Follow [runtime instructions](../src/runtime/AGENTS.md).
  On Apple arm64, [PR #357](https://github.com/runehol/clovervm/pull/357)
  used Apple Clang 21, JIT off and [Release flags](../cmake/StandardProjectSettings.cmake#L26).
  `op_call_intrinsic1` reserves 32 bytes, saves FP/LR at `sp + 16` and
  spills the dispatch target at `sp + 8`. It restores SP before tail
  dispatch but never sets `x29` to the saved pair. Recompiling with
  `-fno-omit-frame-pointer` adds `add x29, sp, #16` with the same frame
  size. Verify marker visibility through a native callback before using
  the frame chain for GC.
- [ ] Record matched Release baselines for fixed-arity and adapted calls,
  recursion, native callbacks and JIT transitions. Include code size,
  handler spill sizes and build configuration.

**Exit check.** The fixtures pass on the existing stack. Each port has
a documented way to reach a handler with the expected SP and return slot.

### ABI probe results

The probe checks the six argument registers at entry, after an indirect
`musttail` and after a direct `musttail`. Each C++ handler passes a local
spill to a native helper. Both transfers must restore the incoming SP, FP
and return address. The final stub returns the updated accumulator.

| Executed on macOS | Arguments in order, thread last | Entry alignment and return | Release tail transfers |
|---|---|---|---|
| Apple Clang 21 and GCC 16.2, arm64 | `x20–x25` | SP aligned to 16, LR in `x30`, result in `x0` | Release 32 bytes before `br` and `b` |
| Apple Clang 21, x86-64 under Rosetta | `r12–r15, rdi, rsi` | RSP + 8 aligned to 16, return PC at [RSP], result in `rax` | Release 16 bytes and pop RBP before each `jmp` |

All three passed at `-O0` and `-O3` with frame pointers both enabled and
omitted. Swapping the code and thread registers in the arm64 checkpoint
failed at entry. Both architecture variants assembled as Linux ELF
objects. Execution on Linux and walking during the helper remain
unverified. The probe leaves the outgoing reservation empty.

## 2. Change interpreted frame layout and binding

Keep the existing stack allocation while changing the layout. Land all
readers and writers of the new offsets together. The physical machine
call and return switch belongs to stage 3.

- [ ] Update `CodeObject`, its builder, register decoding and scope layout
  to the [six-word header](single-stack-interpreter.md#frame-layout-and-dispatch).
  Parameters start at `fp[2]` and grow upwards. Locals start at `fp[-5]`
  and grow downwards. Test indices 125/126 for parameters and 123/124
  for locals, including wide instructions and continuation prefixes.
- [ ] Put each activation's code and saved bytecode PC in its own frame.
  Change call, resume, exception lookup, tracing and caller introspection
  together. Have A call B then C and verify that each return and catch
  uses the right site in A.
- [ ] Make the continuation pair unconditional. Update `Enter`, free
  variables, native handles and root scanning. Check zero and 65,534
  ordinary slots, tagged operand repair, truthiness and operator retry.
- [ ] Separate resolution from binding in `interpreter.cpp` and
  `expanded_call.cpp`. Bind into an ascending, padded outgoing vector.
  Check the [migration cases](single-stack-interpreter.md#frame-layout-dependencies)
  for keyword offsets, the dictionary sentinel and implicit receivers.
- [ ] Cache the guarded function and adaptation entry. Check cache tracing,
  invalidation and transitions between tiers. Exercise each binder with
  the same inputs on a cache miss and a hit.
- [ ] Update JIT bytecode state, frame projections and transition moves
  with the new offsets. Recover a single local across a padding clear.
  Test overlapping moves and both signs of the FP delta in
  [transition tests](../tests/test_aarch64_transition.cpp).
  Decline JIT compilation if a recovery location cannot be encoded.

**Exit check.** Run the interpreter and AArch64 JIT suites while frames
still live on the managed stack. Compare the same functions across tiers,
including side exits, exceptions and forced collection.

## 3. Move execution and walking to the native stack

Develop the stubs, walker and recovery paths against the same layout.
Exercise the A → B → C++ → C case first. Switch dispatch on a port only
when entry, exit, collection and exception transfer work together.

### 3a. Reserve, enter and return

- [ ] Generate reservation labels and binder declarations from one
  [shared list](single-stack-interpreter.md#a-shared-list-of-reservation-entries).
  Resolve the target before the first tail transfer. Preserve transient
  operands and the original instruction PC across it.
- [ ] Reserve the padded output unconditionally. Keep Python re-entry and
  serviced safepoints out of reservation, binding and transfer. Save the
  caller's next PC after successful binding. Check SP restoration and
  error attribution on failure before and after the machine call.
- [ ] Implement the shared call stub and interpreter entry. Adopt the
  vector in place, initialize bytecode state and install the marker.
  Poll after `Enter` clears the slots and again on interpreter resume.
  Verify parameter addresses, alignment and original SP after return.
- [ ] Check [each ABI](single-stack-interpreter.md#platform-requirements).
  Verify AArch64 LR preservation and x86-64 marker relocation for zero,
  odd and even arities. Exercise applicable return protection, including
  deep unwinds around 255 and 510 protected returns. Exclude synthetic
  markers from those counts.

### 3b. Walk, collect and unwind

- [ ] Start at the current safepoint. Pair each saved FP with the return
  PC identifying its caller. Verify marker installation after calls,
  catches and side exits. Check native frame progress and stop at VM entry.
- [ ] Allocate callbacks from the current native SP. Exercise both native
  return epilogues, including malformed exception markers. Preserve C++
  cleanup on the way to an outer Python handler.
- [ ] Migrate [`Interpreter.native_poll_repairs_native_and_managed_roots`](https://github.com/runehol/clovervm/blob/7ed0c5400b6af1f55ead562030c73b86fcecf644/tests/test_interpreter.cpp#L9035-L9064).
  Force a native poll without a callback. Check the helper's registered
  root and the Python caller's alias after relocation. Repeat with nested
  callbacks and an exception.
- [ ] Verify class-body entry, extension initialization, tracing and
  introspection. Identify any opaque native boundary that needs platform
  unwinding or an adapter before allowing collection across it.
- [ ] Exercise the general stack-limit policy on deep recursion and
  exception cleanup. Keep recovery-specific checks out of compiled entry.

### 3c. Preserve the existing JIT capability

- [ ] Switch AArch64 vector entry and side exits with the interpreter.
  Pass the function in `x20` and up to eight arguments in `x0–x7`.
  Release the vector before entering compiled code. Test two closures
  sharing code and a side exit at `CopyFreeVars`.
- [ ] Express spill sources relative to the destination interpreter FP.
  Preserve the incoming link, restore the continuation pair and resume
  with the marker installed. Test growing, shrinking and frameless cases.
- [ ] Keep managed calls and serviced safepoints out of compiled code
  for this stage. A request during binding leaves tier selection unchanged.
  Verify service on interpreter re-entry after return or side exit.

### 3d. Remove the old stack

- [ ] Remove managed stack allocation, sentinel and published frontier,
  including `clover_frame_frontier`, `link_native_entry_frame` and
  `restore_native_caller`. Audit remaining publication users for actual
  safepoint and native rooting needs.
- [ ] Replace tests and documentation that assume separate stack storage.
  Repeat the stage 1 fixtures and Release measurements on each port.

**Exit check.** Interpreter-only and JIT-enabled runs pass with no
separate managed stack. A forced collection in the nested callback finds
both interpreted frames. Normal return, catch and side exit all restore
the expected SP. This is the migration milestone.

## 4. Enable compiled safepoints and direct calls

- [ ] Emit reference maps and index machine PCs weakly. Trace each active
  `JitCodeObject`, its source and its exact direct targets. Run both
  [version replacement tests](single-stack-interpreter.md#verification).
- [ ] Implement compiled polling with writable roots and a preserved
  return address. Inspect a straight-line non-allocating leaf for zero
  polls and a looping leaf for backedge polls only.
- [ ] Enable supported direct managed calls with the same `x20` contract.
  Repeat the nested callback case with compiled A. Collect while A is
  suspended and verify that the repaired values survive return.
- [ ] Side-exit before unsupported raising operations. Verify the
  interpreter executes the operation once and reaches the right handler.

**Exit check.** Each collecting path identifies the exact compiled version
and repairs live values. A raising operation executes once, including
when recovery transfers control to an interpreted handler.

**Deferred work.** Before compiling calls with local handlers, resolve
the [operand representation](single-stack-interpreter.md#deferred-decision-on-call-operands)
and test a handler-only value across a clobbering call. Generated landing
pads and fused binders can follow independently.

## Decisions to close before enabling each path

| Needed by | Decision and evidence |
|---|---|
| Stage 3a | Recover the exact instruction PC after failed entry and transport both transient operands for dynamic getters. Test a wide failing call and a getter with a distinct receiver. |
| Stage 3b | Establish native walkability and cleanup headroom on each ABI. Demonstrate collection across callbacks and an unwind near the stack limit. |
| Stage 4 | Specify entry publication and invalidation, and preservation of a frameless caller's live state during a collecting slow path. Test replacement during suspension and collection with live register arguments. |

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
