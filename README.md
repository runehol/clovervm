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

Requires Clang with C++20 support, CMake, Ninja, and Python 3. Use Clang for the
interpreter's required tail-call support. From the repository root:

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
suite in Release with Clang and GCC. The [heavy reclamation workflow](.github/workflows/heavy-tests.yml)
runs only the heavy tests with Clang Release at 02:17 UTC nightly and can
also be started manually from GitHub Actions.

For a [remembered-set verification run](doc/generational-copying-gc-implementation.md#remembered-set-verification),
configure with `-DCLOVERVM_VERIFY_REMEMBERED_SETS=ON`. This diagnostic walks
reachable objects before collection. Keep it off for benchmarks.

On native AArch64 builds, add `-DCLOVERVM_ENABLE_JIT=ON` to the CMake command to
enable JIT tiering. It is disabled by default.

## Benchmarking

Google Benchmark microbenchmarks compare CloverVM and CPython on the same
workloads. Run them with:

```sh
cmake --build build-release --target run_benchmark
```

The [December 20, 2026 snapshot](benchmark/results/2026-12-20.txt) covers
101 cases at `9dc99aad` on an Apple M4 with 16 GB RAM and macOS 27.2.1.
CloverVM ran in Release with JIT and remembered-set verification off.
CPython 3.15.2 ran with JIT off. The geometric mean across the 94 cases
with a CPython comparison was **2.39×**. These results come from a single
run. Ratios above 1.00× favor CloverVM.

| Benchmark | Throughput | vs CPython 3.15.2 |
| --- | ---: | ---: |
| Recursive Fibonacci | 135M calls/s | 2.29× |
| While loop | 278M iters/s | 5.06× |
| For loop | 346M iters/s | 5.26× |
| Nested for loop | 255M iters/s | 6.68× |
| Class instantiation with `__init__` | 56.5M objects/s | 3.05× |
| Instance attribute read | 208M reads/s | 3.34× |
| Instance attribute write | 220M writes/s | 4.11× |
| Method call | 134M calls/s | 4.15× |
| Function default parameter | 127M calls/s | 3.90× |
| Pystone | 2.37M runs/s | 2.06× |
| Pystone arithmetic | 1.74M runs/s | 3.39× |
| N-body | 4.25M pair interactions/s | 1.17× |
| Mandelbrot | 25.5M iters/s | 1.20× |
