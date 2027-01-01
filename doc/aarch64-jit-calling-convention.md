# AArch64 JIT Calling Convention

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Partial |
| Scope | AArch64 compiled managed argument transport, call adaptation, cross-engine entry, return, and safepoint placement |
| Owning layers | Call-site lowering owns guarded Python adaptation; the AArch64 backend owns argument and result locations; transition adapters own cross-engine reshuffling; the generic allocator and materializer implement the resulting fixed-location constraints and transfers |
| Validated against | Bounded entry and recovery checked against `f97258db` (2026-12-04). Compiled entry and reference maps at `308bad6e` (2026-12-27) |
| Supersedes | N/A |
| Builds on | [CloverVM Function Calling Convention](function-calling-convention.md) |

The implemented boundary enters published AArch64 code from the interpreter
and supports normal return and side-exit recovery. The interpreter and
compiled layouts
[reuse the same storage](jit-register-allocation.md#managed-jit-frame).
[Compiled entry](../src/runtime/interpreter.cpp) bypasses interpreted
`Enter`. A pending safepoint request waits for the next poll.
Automatic tiering is opt-in. Direct calls between compiled Python
functions are future work. The compiled-call
transport sections below describe that future design.

## Boundary Representation

All Python-visible parameters use `TaggedValue` at a non-inlined function
boundary:

```text
function on entry    -> x20 (compiled body requires it only with free variables)
active ThreadState * -> x25
native stack pointer  -> sp
native and compiled FP -> x29
parameter 0..7       -> x0..x7
parameter i >= 8     -> [entry SP + 8 * (i - 8)]
result               -> x0
```

The active `ThreadState *` stays in `x25` throughout compiled execution.
Cross-engine entry installs it and ordinary platform-ABI calls preserve it.

A framed function uses `x29` directly for frame-relative addressing.
A frameless leaf leaves `sp` and `x29` untouched. Compiled code can allocate
`x21` through `x24`. The interpreter uses `x21` as the explicit frame pointer
argument to its C++ handlers. Interpreter resume restores this argument
from `x29` and reloads the caller's code object and bytecode position from
its frame and the dispatch table from the thread.

The initial JIT relies on inlining to eliminate boxing. It does not introduce
representation-specialized entry signatures. A later convention may add such
entries explicitly; arity alone describes the proposed initial boundary.

Native Clover helpers such as `Value handler(ThreadState *, Value, ...)` retain
their platform-ABI signatures. JIT-to-native call preparation moves `x25` into
`x0` and shifts helper arguments into `x1` onward. This loses the old accidental
register-prefix compatibility in exchange for keeping persistent VM context
out of the primary argument, result, and temporary register.

## Planned Compiled Argument Window

Core presents the adapted arguments in logical parameter order. The
physical calling convention is opaque to Core and independent of the
interpreter's parameter layout. Each target assigns argument registers,
stack order, offsets, alignment and padding according to its platform
ABI. The generic allocator sees fixed locations and clobbers. It does
not compute an ABI layout from a Python argument index.

For AArch64, follow the [AAPCS64 parameter passing rules](https://github.com/ARM-software/abi-aa/blob/main/aapcs64/aapcs64.rst#parameter-passing)
for eight-byte tagged arguments. Use a reserved call frame as in
[LLVM's AArch64 backend](https://github.com/llvm/llvm-project/blob/main/llvm/lib/Target/AArch64/AArch64FrameLowering.cpp#L613-L625).
Reserve the maximum outgoing stack argument space once per activation.
The first stacked argument starts at the call-time SP and subsequent
arguments occupy increasing addresses. Padding follows the arguments.

For a compiled managed call, let S be the caller's spill extent in bytes
and M the largest number of stacked eight-byte arguments at any managed
call in the function. With the two-word machine record immediately
below the call-time SP, the layout in bytes is

```text
outgoing_bytes = align_up(8 * M, 16)
call_sp        = caller_fp - align_up(S, 16) - outgoing_bytes
callee_fp      = call_sp - 16
argument i     = call_sp + 8 * (i - 8)       for i >= 8
               = callee_fp + 16 + 8 * (i - 8)
```

For ten parameters, arguments 0 through 7 travel in registers. Argument 8
is at `[call_sp]` and argument 9 at `[call_sp + 8]`. Their incoming
locations are `[callee_fp + 16]` and `[callee_fp + 24]`. A smaller call
uses the same base. The caller can reuse the area after return.

Keep register arguments out of the compiled stack argument area.
[Interpreter frames](callee-owned-frame-convention.md) have their own
canonical homes in ascending order. Entry adapters and recovery must
establish the destination layout, including space for those homes, before
publishing it. They cannot reinterpret the compiled argument area as a
complete interpreter parameter window. The incoming stack arguments
already occupy their interpreter homes once recovery restores FP.

## Planned Guarded Call Adaptation

Compiled call sites inline the adaptation predicted by their call inline
cache. Guards validate the callable, selected `CodeObject`, signature, and
adaptation assumptions. After all guards pass, optimized adaptation may:

- reorder keyword values;
- insert a bound receiver;
- select default values;
- construct other final callee parameters supported by the lowering.

The final adapted parameter vector, not the original bytecode operand order, is
placed in the JIT calling convention. A guard mismatch takes a pre-call side
exit. Its recovery reshuffler reconstructs the original bytecode call state
expected by the interpreter; it does not materialize the speculative adapted
vector.

## Compiled-Call Allocation Contract

The AArch64 backend describes a compiled managed call with ordinary fixed
locations:

```text
caller argument 0..7  -> Use FixedLocation(x0..x7)
caller argument 8..N  -> Use FixedLocation(
                              OutgoingCallArgument(argument_offset))

callee parameter 0..7 -> Def FixedLocation(x0..x7)
callee parameter 8..N -> Def FixedLocation(
                              IncomingParameter(16 + argument_offset))

bare return result      -> FixedLocation(x0)
managed return result   -> FixedLocation(x0)
managed previous fp     -> AnyLocation
```

Ordinary arguments are Early uses and the result is defined Late in
`x0`. `IndirectManagedCall` takes the selected `Function` as an Early
input in `x20` for dispatch and possible interpreter entry.
`DirectManagedCall` targets an exact compiled version without free
variables and omits the function. Both forms keep the same ordinary
argument slots. Allocation supports both forms. Emission remains pending.

For argument `i >= 8`, let `argument_offset = 8 * (i - 8)`. The
[stack locations](jit-reference-maps.md#stack-areas) use different bases.
The caller stores at that offset from its managed call-time SP. The
callee uses the complete FP-relative displacement, including the
16-byte record. Only the caller's outgoing area needs late resolution.

`x25` does not appear as an allocation constraint because it is not an
allocated value. Managed calls inherit the active thread context. Native-helper
lowering adds physical source `x25` to its argument shuffle when producing the
platform-ABI `x0` thread argument.

The 25 allocatable GPRs are `x0` through `x15`, `x19` through `x24`, and
`x26` through `x28`. Registers `x16` and `x17` are backend scratch.
The platform reserves `x18`. The JIT reserves `x25` for the thread,
`x29` for the frame pointer and `x30` for the link register.

Mapped calls reserve every allocatable register at Late, including the
fixed result in `x0`. Every mapped call also clobbers the entire
[outgoing argument area](jit-reference-maps.md#outgoing-argument-locations)
at Late, including slots used only by larger calls. Alignment padding is
excluded. Polls and non-collecting native calls preserve the area.
The generic materializer schedules register shuffles and overflow stores.
The caller's interpreter continuation lives in its own frame.
A direct compiled call takes no fixed `x24` input.

## Restricted Trusted-Handler Calls

The bytecode translator emits `NoSafepointCall` for registered trusted
handlers with one to three arguments that do not safepoint, raise, or call
Python. Allocation alone is permitted. The AArch64 backend supports the
following register convention for `NoSafepointCall`:

```text
x0      = ThreadState * copied from fixed x25
x1..x7 = zero through seven explicit tagged arguments
x0      = tagged result
```

Calls with more than seven explicit arguments are valid IR. AArch64
constraint construction returns `UnsupportedNativeCallArity` before
allocation because native stack arguments are not yet supported.

Each argument is an Early use with a `FixedLocation` requirement in its
ABI register. The result is a Late definition in `x0`. The call clobbers
every other allocatable caller-saved register. The requirement applies to
the argument occurrence. The register allocator can preserve the same
value across the call in a surviving register or an ordinary JIT spill slot.
These calls cannot trigger a safepoint. Spilling a tagged value does not
by itself make that value visible to the collector.

The [emitter](../src/jit/aarch64_cfg_emitter.cpp) decides whether to
build a frame while validating the allocated Machine graph. A nonempty
stack area, explicit stack access, helper call (including `BoxF64`),
poll or side exit requires a frame. Both constant-pool layouts use the
same decision. Collecting calls remain unsupported.

Framed functions save `x29` and `x30` on entry. Both `Return` and
`BareReturn` restore the pair before `ret`. A register-only leaf returns
directly through `x30`. This requires no MachineSSA rewrite.

The [shared BoxF64 stub](../src/jit/aarch64_stubs.cpp) takes the raw double
in `d0` (Early fixed use) and returns a fresh tagged Float in `x0` (Late fixed
definition). It reads the active thread from `x25`. Only the result, reserved
scratch registers `x16` and `x17`, LR and NZCV may change among the managed
registers and flags. The usual call relaxation handles both a direct `bl` and
a far call through `x16`.

Each VM publishes its own stub code once. Only the fresh header and the
canonical Float class's rooted, stable shape are copied from a sample.
The young allocation cursor already carries the collectible pointer tag.
One Float consumes exactly one granule, so equal bounds mean refill.

On exhaustion the stub saves LR and the allocator-visible caller-save
registers in 304 bytes on the native stack, calls `box_float`
with `x0 = x25`, and restores the saved state including `d0`. This helper
can request GC but cannot collect, poll, raise or reenter. The saved words
are untraced. Introducing a safepoint here would require publishing and
repairing all live roots before resuming.

## Shared poll stub

The VM publishes [one poll stub](../src/jit/aarch64_stubs.cpp) alongside
the boxing stub. A framed caller supplies the thread in `x25` and calls
the stub at a site with an exact continuation map. The stub pushes
`x29` and `x30` as a frame record. That record links the stack walker to
the caller's FP and map, even when the assembler expands the call to
a far `blr`. The caller preserves its own incoming link separately.

The stub saves all allocator-visible registers in the thread's transition
register file before passing the thread in `x0` to the runtime. GPRs use
their architectural indices. The low 64 bits of each allocatable SIMD
register use the corresponding index in the SIMD area. The stub reloads
the entire saved set after `ThreadState::poll_safepoint()`, including
callee-saved GPRs that may contain relocated pointers. There is no result
register. Scratch registers and NZCV may change. The register file must
remain available exclusively to this poll until restoration finishes.

## Cross-Engine Calls

The interpreter binds a padded argument vector below its frame and calls
`CodeObject::interpreter_call_entry`. The call establishes the link to
`cl_interpreter_resume`. The function travels in `x20`, the code object
in `x24` and the thread in `x25`.

| [CodeObject](../src/bytecode/code_object.h) state | `interpreter_call_entry` | `jit_call_entry` |
|---|---|---|
| Finalized, interpreted | `cl_interpreter_enter` | Static JIT-to-interpreter adapter |
| Compatible compiled version installed | Vector thunk for the register prefix | Compiled machine entry |

[Finalization](../src/bytecode/code_object_builder.cpp) selects a static
adapter for the bound parameter count. Its address is valid for the
process lifetime. Use `has_jit_code()` to check for compiled code.

[Publication](../src/bytecode/code_object.cpp) retains the version through
`jit_code`, stores its executable address in `jit_call_entry`, then installs
the thunk. The address borrows the version's lifetime. The VM publishes
once under exclusive mutator access. A declined compilation leaves both
entries unchanged.

## Entry And Exit Thunks

Publication selects a [vector entry](../src/jit/aarch64_jit_entry.S) for
zero, two, four, six or eight register slots. For N bound parameters,
[both adapters and recovery](../src/jit/aarch64_jit_entry.h) use
`D = round_up_to_even(min(N, 8))`. The thunk loads `jit_call_entry` from
`x24` into `x16`, loads D slots in pairs into `x0–x7`, advances SP by
`8 * D` bytes and branches through `x16`. With zero arguments only the
target load and branch remain. For N above eight, SP points to argument
8 (zero-based). Any trailing padding stays above the last argument.

In the reverse direction the caller supplies the function in `x20`,
the thread in `x25` and bound arguments in registers and at SP. The
[adapter](../src/jit/aarch64_jit_entry.S) loads the function's code object
into `x24`, subtracts `8 * D` bytes from SP and stores the register pairs.
For an odd arity below eight, the last store includes a padding word.
For nine arguments the ninth argument and its padding stay in place.
The adapter tail-branches to [interpreter entry](../src/runtime/aarch64_interpreter.S)
with the original LR. It has no frame or safepoint. By the first poll
the interpreter owns the complete vector and scans only logical arguments.

The [compiler](../src/jit/jit_compiler.cpp) declines a recovery state
that cannot fit alongside the two inputs of a binary side exit. The
backend also checks the addressing range of emitted stack accesses.

The [test adapter](../tests/aarch64_test_entry.S) loads register arguments
from a padded array and branches directly to generated code with the C++
caller's link intact. Hand-built graphs use the same frame convention.
Mock guard exits restore the machine record through `x29` before returning
a sentinel to the test.

## Side-Exit Register-Save Thunk

The cold block addresses its [transition program](jit-transition-program.md)
in `x16` and branches to the shared thunk. The thunk saves all
allocator-visible registers, including `x21`, before reading two counts
from `BeginTransition`. Both measure eight-byte slots below `x29`.

- `fp_delta_slots` gives the distance D to the interpreter FP. The thunk
  keeps this FP in `x21` across the C++ call.
- `recovery_frame_slots` gives the distance to SP. It is the larger of
  the compiled frame extent and D plus the interpreter's below-FP slots.
  This keeps all spill sources available throughout recovery.

The recovered FP is D slots below the compiled FP. The transition program
rebases every stack source by D before resolving parallel moves. With
eleven parameters, compiled `fp[2]` and recovered `fp[10]` both name
argument 8. An unchanged argument needs no move. Reassigned arguments
still participate in recovery, including cycles between stack slots.

The thunk calls the transition executor with the thread, program and
destination FP. The executor restores the interpreter frame and returns
the accumulator in `x0`. The thunk installs `x21` in `x29` and branches to
`cl_interpreter_resume`.

## Returns

Normal returns put the result in `x0` and return through the incoming
machine link. The interpreter continuation restores its own stack extent,
marker and dispatch state. Caller cleanup works for every supported arity.

An interpreted callee returns with SP pointing at its argument vector
and `x29` restored. A framed compiled caller resets SP using `x29` and
its own frame extent. The
[test caller](../tests/aarch64_test_entry.S) checks the returned SP
before cleanup. Production emission of indirect calls remains planned.

## Safepoints and Side Exits

Interpreted `Enter` polls after initializing the frame. Compiled entry
bypasses that instruction. A pending request can be serviced at a compiled
loop jump, on interpreter return or after recovery. On a side exit,
the transition executor restores the logical frame state and clears
below-FP padding and continuation slots omitted from the snapshot
before the interpreter can poll.

For functions that can call managed code, [MachineSSA lowering](jit-reference-maps.md#compiled-entry-polls)
ensures a mapped poll at normal entry. Loop polls remain in place and
compiled returns omit polling. A [combined stack check](https://github.com/runehol/clovervm/issues/452)
can replace the entry flag check once native stack protection is available.

The [explicit IR poll](jit-reference-maps.md#executable-integration)
uses the reference map for its machine continuation and resumes in the
same activation. A failed call guard uses its own snapshot to reconstruct
the interpreter state. The two operations have independent metadata.

## Desired Direction: Demand-Driven Frame State

The intended long-term direction is analogous to AArch64 leaf-function frame
elision. Compiled entry should not automatically store the current
`CodeObject`, caller frame pointer, return address, and interpreter return
metadata into canonical frame-header cells merely because those cells exist.
A compiled leaf should be able to retain or derive that state, return directly
through `x30`, and avoid an eager managed-frame prologue when no runtime-visible
frame state is required on its successful path.

Frame-state values remain explicit SSA values and block arguments so ordinary
liveness, allocation, splitting, and spilling can determine how they survive.
A non-leaf function may preserve only the values that cross a nested call, and
preservation should be shrink-wrapped to the calling paths where practical.
Register pressure may spill those values through the ordinary allocator rather
than forcing every invocation to use fixed canonical header slots.

Side exits, interpreter transitions, safepoints that require canonical
publication, and unwind paths may materialize the missing frame header on their
uncommon paths. Return-site and compiled-PC metadata may make some caller state
derivable instead of independently preserved.

This section records a desired design direction, not a completed contract. The
exact division between live SSA state, allocator spills, return-site metadata,
and eagerly materialized header fields remains to be designed together with
compiled unwinding and stack walking.

## Required Invariants

- Interpreter-visible frames have a complete padded canonical parameter
  window. Compiled argument transport follows the target ABI.
- Non-inlined Python boundaries use tagged parameters; inlining is the initial
  mechanism for avoiding boxing.
- `x25` contains the active `ThreadState *` throughout compiled execution. It
  is reserved machine context, not an allocator-visible value.
- Framed code uses `x29` as its frame base. The side-exit thunk saves
  the allocated value in `x21` before using it for the interpreter FP.
- Frame allocation and spills use the native stack. The machine record
  holds the incoming FP and LR.
- Compiled arguments zero through seven use `x0` through `x7`. Ordinary
  results use `x0`.
- Successful adaptation determines the callee arity before argument transport.
- Interpreter-to-JIT publication selects a `0`, `2`, `4`, `6`, or `8`
  pair-loading entry thunk from the target `CodeObject` arity and caches its
  address in `JitCodeObject`; entry does not decode arity.
- Return transitions do not depend on arity.
- Both entry adapters leave stack arguments in place above the register prefix.
- Entry adapters preserve the caller's link. Generated code owns LR
  preservation and returns directly to the caller.
- Side exits capture live registers before calling the transition executor.
  Recovery completes before the next interpreter poll.
- Side exits before call commitment reconstruct the original bytecode call
  state rather than the adapted JIT argument vector.
- Safepoints discover every live root regardless of whether its canonical home
  is current.
