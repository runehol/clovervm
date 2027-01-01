# Single-stack implementation plan

| Field | Value |
|---|---|
| Document type | Implementation plan |
| Status | Accepted |
| Implementation | Stages 1–4 complete. Platform and performance follow-ups remain open. |
| Scope | Move Python frames onto the native stack on every port, then enable compiled safepoints and direct managed calls |
| Owning layers | Bytecode owns slot encoding. The interpreter owns binding and dispatch. Assembly owns stack transitions. The runtime owns map lookup, walking and unwinding. The JIT owns compiled frames, map emission and recovery. |
| Validated against | Migration in [#357](https://github.com/runehol/clovervm/pull/357) and macOS ARM64 Debug, JIT Release and focused Release tests, plus x86-64 Release adapter tests under Rosetta at `d4f1feb3`. Compiled recursion verified on macOS ARM64 in JIT Release at `0d919c00`. |
| Supersedes | N/A |

**The stack migration is complete.** Both interpreter ports use the
[native stack](single-stack-interpreter.md). AArch64 executes mapped
polls, cached global reads and guarded fixed-arity calls. Both interpreter
ports and the AArch64 JIT use static intrinsic and extension adapters. The
[original checklist](https://github.com/runehol/clovervm/blob/1f3fba7bbd46edebffef0498d36a845c775de561/doc/single-stack-implementation-plan.md)
records the migration in [#357](https://github.com/runehol/clovervm/pull/357).

## Remaining work before retirement

| Work | Evidence still needed |
|---|---|
| [Platform follow-ups](#platform-follow-ups) | Stack protection, hardware-protected returns and opaque callbacks. |
| [Performance follow-ups](#performance-follow-ups) | Matched entry, binder, callback and recovery measurements across ports. |

Keep the plan active until the outstanding follow-ups have a durable home. Preserve the [baselines](#baseline-results)
and links from the architecture documents when retiring the checklist.

## 1. Establish the baseline

- [x] Retain incremental allocation of positional and keyword temporaries
  from [#437](https://github.com/runehol/clovervm/pull/437) and
  [#438](https://github.com/runehol/clovervm/pull/438). Cover nested calls,
  later arguments that collect, receiver binding and failing calls.
- [x] Exercise Python → C++ → Python re-entry, collection and exceptional
  returns in the [interpreter suite](../tests/test_interpreter.cpp).
- [x] Record [dispatch assembly](single-stack-macos-arm64.md),
  [native callbacks](#native-callback-baseline), [round trips](#jit-round-trip-baseline)
  and [side exits](#jit-side-exit-baseline) before switching stacks.

## 2. Change interpreted frame layout and binding

- [x] Move bytecode state and both continuation slots below the machine
  record. Use [signed FP offsets](single-stack-interpreter.md#bytecode-registers-are-frame-offsets)
  for registers. Parameters ascend and explicit temporary ranges descend.
- [x] Bind into a zero-based vector. Keep argument evaluation, reservation,
  binding and invocation separate. Cache adaptation entries and retain
  reverse mappings for positional, keyword and expanded calls.
- [x] Migrate callers, exception search, precise slot scanning, JIT frame
  projections and recovery together. Validate the layout on the old
  storage before activating the native stack.

## 3. Move execution and walking to the native stack

### Port verification

- [x] Confirm that the [ABI probe](#abi-probe-results) runs with
  `preserve_none` active. Ubuntu ARM64 [Debug](https://github.com/runehol/clovervm/actions/runs/53061180438/job/164306309782)
  and [Release](https://github.com/runehol/clovervm/actions/runs/53061180438/job/164306309808)
  both ran the register and tail-transfer check during build and test.
- [x] Require `preserve_none` at configure time for both assembly ports.
  Preserve frame pointers in C modules and C++ handlers.
  [Linux x86-64 Release](https://github.com/runehol/clovervm/actions/runs/53061180438/job/164306309740)
  passed all 80 shards after the C flag change.

### 3a. Reserve, enter and return

- [x] Share the [reservation list](../src/runtime/call_reservation.def)
  between [AArch64](../src/runtime/aarch64_interpreter.S) and
  [x86-64](../src/runtime/x86_64_interpreter.S). Cover prepared, implicit,
  cached and uncached calls. Operators and descriptors use the
  [three-register convention](single-stack-interpreter.md#shared-three-register-calling-convention).
- [x] Select the executable entry on the code object. The callee owns frame
  allocation and the caller restores SP on return. Tiering in
  [`Enter`](single-stack-interpreter.md#tiering-in-enter) takes effect on the
  next invocation. Pending requests leave tier selection unchanged.
- [x] Fuse reservation and copying for narrow fixed positional calls with
  zero through four arguments and no inserted receiver. Keep the generic
  binder for wide operands, larger arities and missing defaults.

### 3b. Walk, collect and unwind

- [x] Select distinct outermost and recursive entry stubs using the
  thread's managed entry depth. Publish a live walk with `StackWalkScope`
  only during safepoint service. Register native roots independently.
- [x] Follow [native frame records](../src/runtime/native_stack.h) to the
  outermost return. Verify marker recovery, [writable roots and padding](../tests/test_native_stack.cpp),
  nested callbacks, native polls, extension initialization and introspection.
- [x] Count discarded calls during exception search. Exercise
  [catch transfer](single-stack-interpreter.md#interpreted-catch-transfer),
  cleanup, re-raise and return. Search tests cover depths through 511.
  Hardware shadow-stack verification remains separate.

### 3c. Preserve the existing JIT capability

- [x] Publish AArch64 vector entries, pass the function in `x20` and
  support frameless leaves. Use the production ABI for test graphs.
  Keep managed calls and serviced polls out of generated code.
- [x] Rebase spill sources to the recovered FP. Cover both FP deltas in
  [transition tests](../tests/test_aarch64_transition.cpp) and verify
  closure recovery, marker installation and polling after re-entry.
- [x] [SideExitReleasesOversizedSpillArea](../tests/test_aarch64_execution.cpp)
  recovers the deepest spill after its register copy is overwritten.
  The next interpreted callee's FP verifies SP restoration before the
  caller's epilogue can conceal an error.

### 3d. Remove the old stack

- [x] Remove the per-thread stack allocation, sentinel, published frontier
  and separate root walker. Migrate tests to entry depth and live walks.
- [x] Retire the [reservation](#reservation-probe) and
  [round-trip](#native-round-trip-probe) harnesses. Keep register,
  [tagged operand](#tagged-operand-probe), tail-transfer and marker checks.

**Verification.** At activation, macOS passed 3,274 Debug tests, 254 ARM64
Release tests including forced reclamation, 132 ARM64 Release tests with
automatic tiering and 262 x86-64 Release tests under Rosetta. The Release
opcode-frame check passed. After cleanup and the oversized spill regression,
all 3,266 macOS ARM64 Debug tests passed. The new test also passed in
Release. The [Linux CI run](https://github.com/runehol/clovervm/actions/runs/53061180438)
predates that additional test.

## Platform follow-ups

- [ ] [Native stack exhaustion and probing (#450)](https://github.com/runehol/clovervm/issues/450).
  Cover large reservations, entry failure before and after the machine
  call, SP restoration, exact error attribution for wide instructions and
  room for cleanup. Revisit the walker's upper bound. Track Python recursion
  limits separately in [#179](https://github.com/runehol/clovervm/issues/179).
- [ ] Verify normal returns and deep exception unwinds on hardware with
  return protection enabled. For x86-64 CET, exercise counts around 255,
  256 and 510, excluding synthetic markers. Rosetta does not verify CET.
- [ ] Introduce [boundary adapters](single-stack-interpreter.md#where-native-walking-is-reliable)
  when a callback needs to cross opaque frames. Until then both ports
  require a [walkable native chain](clover-c-api.md#frame-pointers-and-native-callbacks).

## Performance follow-ups

- [ ] Review JIT entry, normal return and side exit together. Inspect
  redundant register moves and repeated setup. Repeat the round-trip
  and side-exit measurements on matched builds.
- [ ] Compare decoding positional and keyword operands again in the binder
  with carrying the argument pointer, count and continuation across the
  first `musttail`. Preserve the raising PC on failure.
- [ ] Repeat the stage 1 measurements on each port. Measure intrinsic and
  extension adapter overhead separately against the wrapper baseline.

## 4. Enable compiled safepoints and direct calls

- [x] Move the [reference map table, builder and reader](jit-reference-map-lookup.md#implementation-plan)
  into the runtime for both JIT-enabled and interpreter-only builds.
- [x] Implement the [shared range index](jit-reference-map-lookup.md#shared-executable-range-lookup).
  Use it in the VM to locate JIT code cache slabs by PC.
- [x] Use the same index in each slab to locate a `JitCodeObject` by PC.
  Remove the object from its slab before freeing its metadata.
- [x] Connect uncached JIT reference map lookup. Keep compiled code
  resolution reusable for future exception table lookup.
- [x] Add the VM's direct-mapped reference map cache. Keep lookups read-only
  throughout stack walks. Require exclusive access to publish and
  unpublish entries. Verify that tombstones preserve colliding maps.
- [x] Return the exact borrowed `JitCodeObject` alongside a JIT map on
  both lookup paths. Allow maps without an owner in the cache.
- [x] Scan selected stack and saved GPR cells in place. Verify writable
  repair and untouched gaps in [scanner tests](../tests/test_native_stack.cpp).
- [x] Pair each native FP with its own PC. During collection skip unmapped
  frames, scan ownerless maps and visit the exact stable JIT owner even
  for an empty map. Verify [synthetic walks](../tests/test_jit_code_object.cpp).
- [x] Check the linked static adapter range before slab lookup. Verify
  [extension maps](../tests/test_jit_code_object.cpp) on both ports
  without JIT slabs and after a cache collision.
- [x] Use static [intrinsic and extension adapters](function-calling-convention.md#native-function-entries)
  on both ports. Verify [writable handles](../tests/test_native_module_build.cpp)
  across native re-entry and [exceptional returns](../tests/test_interpreter.cpp).
- [x] Emit maps for compiled polls and trace the source `CodeObject`
  from its compiled version. Verify [collection of the unreachable
  cycle](../tests/test_jit_code_object.cpp).
- [x] Publish the [shared AArch64 poll stub](aarch64-jit-calling-convention.md#shared-poll-stub).
  Verify register preservation and [moving collection through a generated
  caller](../tests/test_aarch64_execution.cpp), including owner tracing
  and repair of caller-saved, callee-saved and stack roots.
- [x] Emit explicit AArch64 `PollWithRefMap` instructions. Verify exact
  continuations after relaxation and pool retry, the clear and pending
  paths, and return of a relocated parameter after full collection.
- [x] Insert polls at all three [loop jumps](../src/jit/core_bytecode_translator.cpp).
  [Execution tests](../tests/test_aarch64_execution.cpp) verify a frameless
  identity function, relocation on taken and fall-through loop jumps,
  and recovery of relocated aliases on a subsequent side exit.
- [x] Publish separate [interpreter and JIT entries](aarch64-jit-calling-convention.md#cross-engine-calls)
  on `CodeObject`. Verify the direct target load in all five vector thunks
  and [calls with zero through eight arguments](../tests/test_aarch64_execution.cpp).
- [x] Copy padded overflow arguments below the adapter record on [AArch64 vector entry](aarch64-jit-calling-convention.md#entry-and-exit-thunks).
  [Execution tests](../tests/test_aarch64_execution.cpp) cover returns through
  arity 16, a default ninth argument, odd and even side exits with permuted
  parameters, and relocation of a stack argument before recovery.
- [x] Install a [JIT-to-interpreter adapter](aarch64-jit-calling-convention.md#cross-engine-calls)
  at AArch64 finalization. The [test caller](../tests/aarch64_test_entry.S)
  checks the exact pre-call SP on return. [Execution tests](../tests/test_aarch64_execution.cpp)
  cover arities zero through twelve and a closure with relocated register
  and stack arguments.
- [x] Insert a [mapped entry poll](jit-reference-maps.md#compiled-entry-polls)
  for Core graphs that can call managed code. Verify placement, coexistence
  with backedge polls and live register, stack and function roots after allocation.
- [x] Force full collection at four successive compiled entries.
  [`RecursiveEntryPollRepairsLiveRoots`](../tests/test_aarch64_execution.cpp#L5609)
  rotates seven objects through five registers and two stack slots. It
  checks relocation of all seven objects, the closure function in `x20`
  and each suspended caller’s return value. The test builds Core directly
  because `CopyFreeVars` currently exits to the interpreter. The
  [combined stack limit check](https://github.com/runehol/clovervm/issues/452)
  follows separately after native stack protection.
- [x] Test [suspended-version lifetime](../tests/test_aarch64_execution.cpp) separately from direct target lifetime.
  Suspend A in an interpreted callback, install B for the same source
  and collect while the stack alone keeps A live. Verify A’s continuation
  still selects its own map, A resumes with a repaired value, and a later
  collection removes A after return. Only the fixture replaces an installed version.
- [x] Restore the incoming SP in both adapters. Verify back-to-back wide
  calls across interpreted, compiled and side-exiting callees without
  per-call cleanup in the compiled caller.
- [x] Preserve the compiled record on side exit. Pair the extra return with
  a real `bl` and classify both JIT-to-interpreter return labels. Verify
  adjacent adapters during collection and interpreter exception search.
- [x] Require a compiled function input only for bodies with free variables.
  Verify entry maps and early recovery with and without `CopyFreeVars`.
- [x] Lower direct and indirect managed calls through allocated Machine IR.
  Verify the indirect function input in `x20`, argument locations and maps.
- [x] Emit indirect calls through `jit_call_entry` and verify compiled and
  interpreted callees, including closures.
- [x] Trace direct targets through the caller's tagged constant pool.
  Verify root repair while a compiled caller is suspended across direct
  and indirect calls, including an interpreted callback into compiled code.
- [x] Run the [direct call lifetime test](single-stack-interpreter.md#verification)
  with a separately installed version and verify reclamation after the
  last caller dies. Publication of a function entry is still one-shot.
- [x] Lower [guarded fixed-arity positional calls](jit-compiler-and-ir.md#guarded-positional-calls).
  [Execution tests](../tests/test_aarch64_execution.cpp) verify direct target
  selection, reordered arguments after an identity mismatch and constructor
  invalidation when the class stays the same but `__init__` changes.
  Other binding and adaptation modes still use the interpreter.
- [x] Translate [cached global reads](jit-compiler-and-ir.md#cached-global-reads).
  Verify rebinding, moving collection of an overflow value, builtin
  shadowing and `NameError` when a deleted name's value goes unused.
  Both recursive calls in [Fibonacci](../benchmark/recursive_fib.py)
  reach MachineSSA as indirect calls.
- [x] Search across suspended compiled callers and count each discarded
  machine call, including adapters. [Frame tests](../tests/test_jit_code_object.cpp)
  check the count. Hardware verification remains a [platform follow-up](#platform-follow-ups).
- [x] Exit before a positional call with a local handler.
  [ExceptionCrossesDirectAndIndirectManagedCalls](../tests/test_aarch64_execution.cpp)
  verifies exception identity, exactly one invocation and a preserved
  local across the protected call. The test first interprets the leaf,
  then compiles it and exercises its side exit.

**Verification at `494a8e30`.** Full macOS ARM64 Debug and JIT Release
checks passed. Release skipped one assertion-only sweep bitmap test.

**Fibonacci at `e9c03ee4`.** On Apple M4 the median of five Release
runs of `BM_RecursiveFibonacci/25`
was 827.9 million calls/s with tiering and 138.4 million calls/s without.
CPython 3.15.2 with its JIT disabled reached 59.6 million calls/s.
Each evaluation counts 242,785 calls. The JIT dump shows a `blr x16` at
each recursive site. The recursive entry test above covers forced collection
separately from this throughput measurement.

**Exit check.** Each collecting path identifies the exact compiled version
and repairs live values. A raising operation executes once, including
when recovery transfers control to an interpreted handler.

**Follow-ups.** Evaluate caching entry pointers on `Function` to shorten
indirect dispatch. Measure the extra storage and determine how existing
closures would observe publication on their shared `CodeObject`. Review
whether Core snapshots still need FP and LR now that the side-exit thunk
installs both machine slots.

Before compiling calls with local handlers, resolve
the [operand representation](single-stack-interpreter.md#deferred-decision-on-call-operands)
and test a handler-only value across a clobbering call. Generated landing
pads and further binder specializations can follow independently.

Before enabling production version replacement, specify synchronization
and invalidation. Before allowing a collecting slow path in a frameless
caller, specify how it preserves live registers and the return address.

## Verification for implementation changes

- Run `ninja -C build-debug all check` for each implementation change.
  Exercise ordinary execution with `CLOVERVM_ENABLE_JIT=OFF` and repeat
  with `CLOVERVM_ENABLE_JIT=ON` on native AArch64.
- Run forced-reclamation fixtures separately with
  `build-release/tests/test_clovervm`. Run
  `cmake --build build-release --target check_opcode_frames` for dispatch
  and frame changes.
- Compare matched Release runs using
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
| Linux ARM64 | Clang | [Debug and Release passed on native runners](#port-verification). |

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

Retired after activation. The harness connected production reservation
stubs to test binders for zero through four parameters. It checked the
target and padded byte count and detected writes to unused x86-64 slots.

The original eleven stubs passed on macOS ARM64 with Apple Clang 21 and GCC 16.2
and on macOS x86-64 with Apple Clang 21 under Rosetta. The Linux assembly
was cross-assembled for both targets.

### Native round-trip probe

Retired after activation. The harness exercised outermost and recursive
entry with zero through seven arguments, nested calls with zero through
four arguments, caller cleanup and exception unwinding. The interpreter
tests now exercise the production endpoints directly. The remaining
[ABI probe](../tests/interpreter_abi_probe.cpp) checks compiler behavior.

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
