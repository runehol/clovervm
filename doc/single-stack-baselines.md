# Single-stack measurements and port verification

| Field | Value |
|---|---|
| Document type | Historical note |
| Status | Accepted |
| Implementation | N/A |
| Scope | ABI probes, interpreter dispatch, native callbacks and AArch64 JIT transitions |
| Owning layers | Interpreter, runtime assembly and JIT |
| Validated against | [Stack migration #357](https://github.com/runehol/clovervm/pull/357) and the revisions listed with each measurement |
| Supersedes | N/A |

These measurements span the migration from separate stacks to the
[single-stack calling convention](single-stack-interpreter.md). Stage 1
measured the original interpreter. Stage 2 changed the frame layout and
binder. Stage 3 moved execution to the native stack. Stage 4 added
compiled safepoints and managed calls.

Compare matched Release builds on the same hardware with the same compiler
and tiering settings. Measure JIT transitions, binder operand decoding
and native adapter costs separately.

## Port verification

The ABI probe ran with `preserve_none` active. Ubuntu ARM64
[Debug](https://github.com/runehol/clovervm/actions/runs/53061180438/job/164306309782)
and [Release](https://github.com/runehol/clovervm/actions/runs/53061180438/job/164306309808)
both ran the register and tail-transfer check during build and test.
Both assembly ports require `preserve_none` at configure time. C modules and C++
handlers preserve frame pointers.
[Linux x86-64 Release](https://github.com/runehol/clovervm/actions/runs/53061180438/job/164306309740)
passed all 80 shards after the C flag change.

**Verification.** At activation, macOS passed 3,274 Debug tests, 254 ARM64
Release tests including forced reclamation, 132 ARM64 Release tests with
automatic tiering and 262 x86-64 Release tests under Rosetta. The Release
opcode-frame check passed. After cleanup and the oversized spill regression,
all 3,266 macOS ARM64 Debug tests passed. The new test also passed in
Release. The [Linux CI run](https://github.com/runehol/clovervm/actions/runs/53061180438)
predates that additional test.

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

### Compiled recursion

**Fibonacci at `e9c03ee4`.** On Apple M4 the median of five Release
runs of `BM_RecursiveFibonacci/25`
was 827.9 million calls/s with tiering and 138.4 million calls/s without.
CPython 3.15.2 with its JIT disabled reached 59.6 million calls/s.
Each evaluation counts 242,785 calls. The JIT dump shows a `blr x16` at
each recursive site.
