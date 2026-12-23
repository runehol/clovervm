# Project Description

This repository contains clovervm, a Python VM.

# Collaboration style

- Treat collaboration as engineering review. Challenge proposals that conflict
  with maintainability, performance evidence, Python semantics, or the codebase;
  explain the risk and what evidence would resolve uncertainty.
- Use `clovervm-parallel-wave-coordinator` to coordinate human-directed waves.
  At the start of every delegated worktree task, load and follow
  `clovervm-parallel-intent-review` as the worker skill, even for a single
  delegation that names no skill or wave. This includes research, readiness
  and prerequisites. If the task later moves to implementation, use the same
  worker skill for the sketch and approval gate. Core bytecode, interpreter
  execution and core codegen changes require a separate, explicit human scope
  decision.
- When authorized to open a PR, open it ready for review by default. Create a
  draft only when the user asks for one.
- Every new parallel task gets its own worktree, including readiness/research
  chats and prerequisites launched from worker chats. This standing instruction
  applies even when the launch request omits “with a worktree.” Verify the new
  chat uses its own worktree, not the primary checkout or another task's tree.
  Before an existing research chat begins implementation, move it and any
  task-owned changes into its own worktree; implementation approval alone does
  not authorize editing the shared checkout. Preserve unrelated changes.
- Before other nontrivial new designs, including deep single-thread work, use
  `implementation-readiness-review` to agree on a compact sketch unless an
  equivalent sketch is already agreed. Use the appropriate review rather than
  imposing both; keep sketch details in the skills.
- Complete agreed work autonomously, including verification and fixes caused by
  the change. Stop to discuss unresolved material decisions or deviations in
  public API, Python-visible semantics, error behavior, cache invalidation,
  object layout, ownership/lifetime, subsystem boundaries, or VM invariants.
  Routine implementation choices within the agreed design do not need approval.

# Architecture and layering

- Parser/AST owns syntax and source structure; codegen lowers Python-visible
  semantics into bytecode; opcode handlers execute bytecode while preserving
  dispatch shape; runtime object helpers own object semantics, allocation,
  descriptors, and type behavior. Native modules must not reach into interpreter
  frame machinery. Keep unchecked primitives free of Python-visible policy.
- Follow nearby patterns when introducing helpers, types, opcodes, AST nodes,
  cache structures, or ownership patterns. The absence of a local pattern alone
  does not require approval; a material design decision under the rule above does.
- For cross-subsystem designs, make the owning layer, existing pattern,
  preserved invariants, and verification visible in the implementation sketch.
- Prefer updating all in-repo users over adding compatibility machinery for old
  internal APIs. New metadata, fallback paths, and cross-layer shortcuts that
  change the agreed design require discussion.
- New abstractions should remove real complexity, preserve a VM invariant, or
  follow an established project pattern, rather than only reduce one or two
  local call sites.
- For builtin dunder methods and trusted handlers, use
  `clovervm-builtin-dunder-handlers` for type-specific implementation and resolver
  contracts. For interpreter dispatch changes, follow `src/runtime/AGENTS.md`.

# Changing code

- Run `clang-format -i` on every touched C++ source or header file so it matches the repository's `.clang-format`. Never run `clang-format` on `CMakeLists.txt` files.
- Use `build-debug/` for local builds. This project requires Clang for correct tail-call behavior in the interpreter (`MUSTTAIL`), so configure debug builds with `cmake -S . -B build-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++`. Use `cmake --fresh -G Ninja -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++` when a clean reconfigure is needed.
- Use `build-release/` for benchmark runs. If it is missing, configured with the wrong generator, or appears stale after dependency changes, reconfigure it with `cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release`.
- For implementation or build changes, run `ninja -C build-debug all check`
  before finalizing. Use focused checks during iteration; repeat verification
  when subsequent changes affect it. Documentation/instruction-only edits need
  relevant content, link, and format checks, not a VM build.
- Use `build-release/tests/test_clovervm` for separate forced-reclamation
  runs, including fixtures that collect at every safepoint. Keep the regular
  Debug check above.
- Before pushing to `main`, run `ninja -C build-release all check` at the
  exact commit being pushed. This release check is optional for pushes to PR
  branches, including when a task skill refers to pre-push release checks.
- Give build and test commands 30 seconds on launch. If the command is still
  running, wait 30–60 seconds on the existing session before each subsequent
  status check.
- Run benchmarks with `cmake --build build-release --target run_benchmark`.
- On the shared macOS host, serialize substantial builds/full checks with
  exclusive `fcntl.flock` on `/private/tmp/clovervm-next-wave-build.lock`. While
  holding it, let Ninja use its default parallelism: omit `-j` and remove explicit
  parallelism overrides from build wrappers. Use isolated existing per-process
  `TMPDIR`s. Performance measurements keep exclusive access and a quiet machine.
- `ccache` is picked up at CMake configure time. If a configure or build step hits sandbox restrictions because of `ccache`, ask for elevated permissions instead of disabling `ccache` or reconfiguring the build to avoid it.
- Run git commands one at a time. Do not launch multiple git commands in parallel, because repository locking can make them fail.
- Prefer rebasing local work onto upstream changes over creating merge commits
  whenever the local commits have not been published and can be safely
  rewritten.
- Run `gh` commands with elevated privileges so GitHub authentication works.
- Prefer interpreter tests for semantics and end-to-end behavior. Keep codegen tests focused on high-value structural guarantees such as specific lowering patterns, call conventions, or optimizations that interpreter tests would not pin down well.
- When designing AST shapes for Python syntax, consult CPython's `Parser/Python.asdl` and borrow its structure where it fits clovervm before inventing a different local representation.

# Code style
- This is a C++20 code base.
- Prefer explicit local variable types when they help the reader reason about
  the code, especially for domain-specific types and function call results.
  Use `auto` when the initializer makes the type clear, for iterators,
  structured bindings and lambdas, or when spelling out the type would add
  clutter without useful information.
- Always make ownership, rooting and lifetime semantics visible at the
  declaration site. Avoid `auto` when it would obscure whether a value is
  borrowed, rooted, managed or owned, particularly for GC-managed values.
- Prefer `enum class` over `bool` for function parameters and non-type template
  parameters that select a behavior or mode. Use named enum values at call sites
  and in template arguments instead of bare `true`/`false` flags, e.g.
  `ItemKeyKind::Slice` rather than `true`.
- Prefer include guards over `#pragma once` in headers.
- Name include guards consistently. Follow the existing repository convention, e.g. `CL_SLAB_ALLOCATOR_H`.
- For fixed-width integer and size types, include `<cstdint>` or `<cstdlib>`/`<cstddef>` as needed and use unqualified names like `int64_t` and `size_t`.
- Prefer small non-virtual accessor definitions in headers so they are easy to inline.

# Pending exception propagation
- Functions that can set or propagate pending exception state must make that fallibility explicit in the return type. Native/interpreter boundary APIs generally return `[[nodiscard]] Value`: success is the natural result or `Value::None()`, failure is `Value::exception_marker()`. Typed/internal APIs may return `[[nodiscard]] Expected<T>`, including non-`Value` payloads such as `Expected<int32_t>`.
- This contract is transitive. `CL_PROPAGATE_EXCEPTION(...)` and `CL_TRY(...)` propagate fallibility upward; only explicit local handling may clear pending exception state. Opcode handlers must use the interpreter-specific propagation path rather than plain `CL_TRY`.
- Keep unchecked primitives free of pending-exception semantics; callers must prove validity before using them.

# Ownership semantics
- `Value` and `TValue<T>` are borrowed handles. Use them for C++ parameters and for locals whose lifetime is managed elsewhere.
- `TValue<T>` should be preferred over `Value` when the value is known to satisfy a specific semantic type, such as `String`, `SMI`, `CLInt`, or a concrete `Object` subclass.
- `Optional<T>` should be used when `None` is a valid absence state, for example `Optional<TValue<String>>`.
- Use `StackRoot<>` for a tagged value or `StackHeapRoot<T>` for a heap pointer that must survive a safepoint. Pass an explicit `ThreadState *`, destroy stack roots in reverse construction order and reload through the root after re-entry.
- For arbitrary removal use `RegisteredRoot<T>` or `RegisteredHeapRoot<T>`. Use `RegisteredBorrowedRoot<T>` or `RegisteredBorrowedHeapRoot<T>` when the collector must repair an existing writable slot. Keep its address stable until the last unregister. Registration can allocate native memory.
- `Borrowed<T>` and `BorrowedHeap<T>` are views. The owner must keep the cell live and visible to GC throughout the borrow. See [native rooting policies](doc/native-rooting-policies.md#choosing-a-root).
- Store managed fields in `Member<T>` or nullable internal pointers in `MemberHeapPtr<T>`. Expose the slots through the layout scanner, including slots in native containers. Storing a field alone does not make it visible to tracing.
- Prefer `StackRoot<TValue<T>>` and `Member<TValue<T>>` for known types. Use untyped values for heterogeneous data or sentinels such as `not_present`. See [ownership](doc/typed-handles-and-expected.md#ownership).
