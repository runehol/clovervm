# clovervm - Clover Virtual Machine

A Python VM experiment with a bytecode interpreter, shape-based objects, and
an opt-in AArch64 baseline JIT. Very much work-in-progress: the Python language
and standard library are incomplete, and CPython compatibility is not guaranteed.

## Runtime design

- V8-inspired register/accumulator bytecode.
- Tagged values keep small integers, booleans, and `None` allocation-free.
- Shape-based object layouts and inline caches for dynamic operations.
- Full non-moving tracing GC and an optional AArch64 baseline JIT.

See the [architecture map](doc/architecture.md),
[calling convention](doc/callee-owned-frame-convention.md),
[semantic deviations](doc/python-deviations.md),
and [standard-library coverage](doc/stdlib-module-bringup-checklist.md) for details.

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

# Run the full suite, including broad reclamation stress tests.
ninja -C build-debug check-all
```

Tests in suites whose names start with `Heavy` are broad fixtures replayed with
forced reclamation. Small, focused lifetime and safepoint regressions stay in
the regular suite. Use the `Heavy` suite prefix for new broad stress replays,
including parameterized fixture classes.

CTest can also select the heavy tests separately.

```sh
ctest --test-dir build-debug -L '^regular$' --output-on-failure
ctest --test-dir build-debug -L '^full$' --output-on-failure
ctest --test-dir build-debug -L '^full$' -LE '^regular$' --output-on-failure
```

Regular tests carry both labels; broad stress replays carry only `full`.
Unfiltered CTest and direct `test_clovervm` execution also run the full suite.
Pull requests and pushes to `main` run the regular suite in Debug and Release
with Clang and GCC. The [heavy reclamation workflow](.github/workflows/heavy-tests.yml)
runs only the heavy tests with Clang Release at 02:17 UTC nightly and can
also be started manually from GitHub Actions.

For a release build:

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C build-release all
```

On native AArch64 builds, add `-DCLOVERVM_ENABLE_JIT=ON` to the CMake command to
enable JIT tiering. It is disabled by default.

## Advisory clang-tidy

After configuring the Debug build, run the seven checks in
[`.clang-tidy`](.clang-tidy) against the CMake compilation database:

```sh
python3 tools/run_clang_tidy.py
```

The pass scans first-party C++ sources, reports repeated header warnings once,
and exits successfully when there are only advisory findings. A failed
analysis, including a Clang parse error, produces a nonzero exit status.
Use `--clang-tidy /path/to/clang-tidy` to select an LLVM installation.

To include the standalone [CloverLint build](tools/cloverlint/DESIGN.md), configure
it with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` and pass both build directories:

```sh
python3 tools/run_clang_tidy.py build-debug build-cloverlint
```

## Benchmarking

Google Benchmark microbenchmarks compare CloverVM and CPython on the same
workloads. Run them with:

```sh
cmake --build build-release --target run_benchmark
```

Benchmark snapshot for `87581ae9`, measured on December 14, 2026 on an
Apple M4 with 16 GB RAM and macOS 27.2.1. CloverVM ran in Release mode
with JIT disabled.
The [full suite output](benchmark/results/2026-12-14.txt) includes all 109
cases from this single run. Ratios above 1.00x favor CloverVM.

| Benchmark | Throughput | vs CPython 3.15.2 |
| --- | ---: | ---: |
| Recursive Fibonacci | 134M calls/s | 2.30x |
| While loop | 279M iters/s | 5.21x |
| For loop | 350M iters/s | 5.17x |
| Nested for loop | 257M iters/s | 6.46x |
| Class instantiation with `__init__` | 39.2M objects/s | 2.17x |
| Instance attribute read | 224M reads/s | 3.51x |
| Instance attribute write | 232M writes/s | 4.28x |
| Method call | 133M calls/s | 4.00x |
| Function default parameter | 124M calls/s | 3.99x |
| Pystone | 2.19M runs/s | 1.94x |
| Pystone arithmetic | 1.8M runs/s | 3.46x |
| N-body | 3.23M pair interactions/s | 0.879x |
| Mandelbrot | 18.5M iters/s | 0.889x |
