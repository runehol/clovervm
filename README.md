# clovervm - Clover Virtual Machine

A Python VM experiment with a bytecode interpreter, shape-based objects, and
an opt-in AArch64 baseline JIT. Very much work-in-progress: the Python language
and standard library are incomplete, and CPython compatibility is not guaranteed.

## Runtime design

- V8-inspired register/accumulator bytecode.
- Tagged values keep small integers, booleans, and `None` allocation-free.
- Shape-based object layouts and inline caches for dynamic operations.
- Generational copying GC. Minor collections promote young survivors. Full
  collections also copy live old objects and sweep stable storage.
- An optional AArch64 baseline JIT.

See [development priorities](doc/development-priorities.md) for upcoming work
and [collector implementation](doc/generational-copying-gc-implementation.md)
for scheduling, root scanning and measurements.

The [architecture map](doc/architecture.md),
[calling convention](doc/callee-owned-frame-convention.md),
[semantic deviations](doc/python-deviations.md),
and [standard-library coverage](doc/stdlib-module-bringup-checklist.md)
cover the runtime in more detail.

## Build and run

Requires Clang with C++20 support, CMake, Ninja, Python 3, and system zlib development
files (zlib 1.2.6 or later). Use Clang for the interpreter's required tail-call support. From the repository root:

```sh
cmake -S . -B build-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build-debug all

# Run a source file or a short command.
./build-debug/src/clovervm your_program.py
./build-debug/src/clovervm -c 'print(1 + 2)'

# Run the regular suite (includes focused reclamation tests).
ninja -C build-debug check

# Configure Release for benchmarks and broad reclamation stress tests.
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build-release all

# Run the full suite, including broad reclamation stress tests.
ninja -C build-release check-all
```

The `check` and `check-all` targets each run 80 deterministic GoogleTest shards.
Ninja controls how many jobs run at once. Use `-k 0` to keep running shards
after a failure. Per-shard XML reports are under
`build-debug/tests/check-shards/Debug/` for the regular Debug suite and
`build-release/tests/check-all-shards/Release/` for the full Release suite.

Tests in suites whose names start with `Heavy` are broad fixtures replayed with
forced reclamation. Small, focused lifetime and safepoint regressions stay in
the regular suite. Use the `Heavy` suite prefix for new broad stress replays,
including parameterized fixture classes.

CTest can also select the heavy tests separately.

```sh
ctest --test-dir build-debug -L '^regular$' --output-on-failure
ctest --test-dir build-release -L '^full$' --output-on-failure
ctest --test-dir build-release -L '^full$' -LE '^regular$' --output-on-failure
```

Regular tests carry both labels; broad stress replays carry only `full`.
Unfiltered CTest and direct `test_clovervm` execution also run the full suite.
Pull requests and pushes to `main` run the regular suite in Debug and the full
suite in Release with Clang on Ubuntu x64 and ARM64. CI enables automatic JIT
tiering for both ARM64 builds and disables it for both x64 builds. Lean proofs
and differential checks run on x64 Debug.

For a [remembered-set verification run](doc/generational-copying-gc-implementation.md#remembered-set-verification),
configure with `-DCLOVERVM_VERIFY_REMEMBERED_SETS=ON`. This diagnostic walks
reachable objects before collection. Keep it off for benchmarks.

On native AArch64 builds, add `-DCLOVERVM_ENABLE_JIT=ON` to the CMake command to
enable JIT tiering. It is disabled by default.

## Benchmarking

These workloads run the same Python code on CloverVM and CPython. Timings are
medians of three measurements on an Apple M4, except for Fibonacci and
Pystone, which use the single full-suite run.
CloverVM ran in Release. Both CloverVM and CPython 3.15.2 ran with JIT off.
Ratios above 1.00× favor CloverVM.

| Workload | Input | CloverVM time | CPython / CloverVM |
| --- | --- | ---: | ---: |
| Richards scheduler | 1,000 idle ticks | 0.71 ms | 1.90× |
| Havlak loop finder | 1,500 inner iterations | 1,488.61 ms | 1.19× |
| Ray tracing | 100 × 100 pixels | 135.99 ms | 0.99× |
| Hexiom puzzle solver | size-3 board | 2.46 ms | 1.06× |
| N-queens | 10 queens | 6.49 ms | 1.91× |
| Spectral norm | N=130 | 63.30 ms | 0.84× |
| Fannkuch (pyperformance) | N=9 | 86.86 ms | 2.12× |
| Fannkuch-redux | N=9 | 144.38 ms | 2.03× |
| Recursive Fibonacci | N=25 | 1.87 ms | 2.28× |
| Pystone | 10,000 iterations | 4.25 ms | 2.19× |

The [December 23, 2026 snapshot](benchmark/results/2026-12-23.txt) includes
individual measurements and the full suite, including the microbenchmarks.
Run the suite with:

```sh
cmake --build build-release --target run_benchmark
```
