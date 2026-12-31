# Single-stack implementation plan

| Field | Value |
|---|---|
| Document type | Implementation plan |
| Status | Draft |
| Implementation | Partial. Stage 1 regression tests and interpreter benchmarks complete. Port checks and standalone entry measurements remain. |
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
- [x] Enable [frame pointers](../CMakeLists.txt#L20-L29) for project C++
  targets. Allow Clang to omit leaf records on x86-64. Walk from the
  probe's native helper through the opcode and binder on separate calls.
  Require the marker paired with the expected interpreter FP both times.
  [PR #357](https://github.com/runehol/clovervm/pull/357).
- [ ] Capture Release assembly for a spilling handler, a native helper
  call and both six-argument `musttail` transfers on each target ABI.
  Identify the live FP, return slot, stack alignment and thread register
  at each transfer. Follow [runtime instructions](../src/runtime/AGENTS.md).
  On Apple arm64 with Apple Clang 21 and JIT off, Release
  `op_call_intrinsic1` reserves 32 bytes, saves FP/LR at `sp + 16` and
  spills the dispatch target at `sp + 8`. With frame pointers enabled,
  `add x29, sp, #16` links the saved pair without increasing frame size.
  The handler restores SP before tail dispatch.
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
- [ ] Measure standalone native entry and verify the execution path.

**Exit check.** The fixtures pass on the existing stack. Each port has
a documented way to reach a handler with the expected SP and return slot.

### ABI probe results

The assembly entry saves the real return address in a simulated interpreter
frame and installs a trapping marker in LR or the x86-64 return slot.
Both C++ handlers pass a local spill to a native helper. While each
handler is live, the helper follows its own saved FP and checks the
handler's saved FP and return PC against the interpreter frame and marker.
The probe checks all six argument registers, SP, FP and marker at entry,
after the indirect `musttail` and after the direct `musttail`. The final
stub discards the marker and returns the updated accumulator to C++.

| Executed on macOS | Arguments in order, thread last | Entry alignment and return | Release tail transfers |
|---|---|---|---|
| Apple Clang 21 and GCC 16.2, arm64 | `x20–x25` | SP aligned to 16, LR in `x30`, result in `x0` | Release 32 bytes before `br` and `b` |
| Apple Clang 21, x86-64 under Rosetta | `r12–r15, rdi, rsi` | RSP + 8 aligned to 16, return PC at [RSP], result in `rax` | Release 16 bytes and pop RBP before each `jmp` |

All three passed at `-O0` and `-O3` with frame pointers enabled. With
`-O3 -fomit-frame-pointer`, both Clang targets missed the marker on both
calls despite restoring the registers at the tail transfers. Both
assembly variants assembled as Linux ELF objects. Linux execution remains
unverified. The probe leaves the outgoing reservation empty. Stage 3
covers real callbacks and marker relocation during reservation.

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
