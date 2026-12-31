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
and supports normal return and side-exit recovery. Entry accepts up to eight
logical parameters. The interpreter and compiled layouts
[reuse the same storage](jit-register-allocation.md#managed-jit-frame).
[Compiled entry](../src/runtime/interpreter.cpp) bypasses interpreted
`Enter`. A pending safepoint request waits for the next poll.
Automatic tiering is opt-in. Stack-passed parameters and direct calls
between compiled Python functions are future work. The compiled-call
transport sections below describe that future design.

## Boundary Representation

All Python-visible parameters use `TaggedValue` at a non-inlined function
boundary:

```text
managed frame pointer -> x21
interpreter PC       -> x22
owning CodeObject *  -> x24
active ThreadState * -> x25
native stack pointer  -> sp
native frame pointer  -> x29
parameter 0..7       -> x0..x7
parameter 8..N       -> reserved for future stack-passed arguments
result               -> x0
```

`x25` is the fixed Clover JIT thread register. The active `ThreadState *` is
reserved machine context alongside the managed frame pointer in `x21`; it is
not a Python argument, Core SSA value, bytecode-state position, Snapshot value,
allocator member, or backend scratch register. Every compiled function
preserves it simply by never writing it. Cross-engine entry installs it and
ordinary platform-ABI calls preserve it.

`x21` is the fixed Clover JIT managed-frame register. It is also reserved
machine context rather than an allocated value. Generated frame state, spills,
and outgoing managed argument windows use `x21`-relative addressing. Native
`sp` and `x29` retain their platform ABI meanings, and generated code never
places managed values on the native stack. Ordinary generated return restores
the caller's `x21` from
the managed frame header before returning.

`x22` and `x24` hold the interpreter PC and owning `CodeObject *` at
interpreter boundaries. Together, `x21`, `x22`, `x24`, and `x25` match the
registers Clang assigns to the corresponding interpreter state under the
`preserve_none` dispatch convention. Only `x21` and `x25` retain those meanings
throughout compiled execution. The allocator may reuse `x22` and `x24`, then
return and side-exit lowering restore their boundary values. Ordinary C and C++
helpers preserve these callee-saved registers under the generic AAPCS64 and
Apple arm64 conventions.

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

Today the managed stack is separate. Use a logical call SP derived from
the managed FP in `x21`. Native `sp` and `x29` retain their platform roles.
On a unified stack the intent is to use `x29` as FP and adjust `sp` in the
prologue and epilogue. Actual native calls always obey the platform ABI
on the native stack. A managed-stack address cannot stand in for native SP.

For a compiled managed call, let S be the caller's spill extent in bytes
and M the largest number of stacked eight-byte arguments at any managed
call in the function. With the planned four-word managed header immediately
below the call-time SP, the layout in bytes is

```text
outgoing_bytes = align_up(8 * M, 16)
call_sp        = caller_fp - align_up(S, 16) - outgoing_bytes
callee_fp      = call_sp - 32
argument i     = call_sp + 8 * (i - 8)       for i >= 8
               = callee_fp + 32 + 8 * (i - 8)
```

For ten parameters, arguments 0 through 7 travel in registers. Argument 8
is at `[call_sp]` and argument 9 at `[call_sp + 8]`. Their incoming
locations are `[callee_fp + 32]` and `[callee_fp + 40]`. A smaller call
uses the same base. The caller can reuse the area after return.

Keep register arguments out of the compiled stack argument area.
[Interpreter frames](callee-owned-frame-convention.md) have their own
canonical homes in descending order. Entry adapters and recovery must
establish the destination layout, including space for those homes, before
publishing it. They cannot reinterpret the compiled argument area as a
complete interpreter parameter window. The current eight-parameter limit
remains until those paths support overflow.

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

## Planned Compiled-Call Allocation Contract

The AArch64 backend describes a compiled managed call with ordinary fixed
locations:

```text
caller argument 0..7  -> Use FixedLocation(x0..x7)
caller argument 8..N  -> Use FixedLocation(
                              OutgoingCallArgument(argument_offset))

callee parameter 0..7 -> Def FixedLocation(x0..x7)
callee parameter 8..N -> Def FixedLocation(
                              IncomingParameter(32 + argument_offset))

bare return result      -> FixedLocation(x0)
managed return result   -> FixedLocation(x0)
managed return PC       -> FixedLocation(x22)
managed return CodeObject -> FixedLocation(x24)
managed previous fp     -> AnyLocation
```

Ordinary arguments are Early uses. Only a closure call has an additional
Early input in `x20` for the closure tuple. Both families define their
result Late in `x0`. The closure consumes no ordinary argument slot.
Machine IR supports stack arguments for both managed call families.
Interpreter entry remains limited to eight parameters.

For argument `i >= 8`, let `argument_offset = 8 * (i - 8)`. The
[stack locations](jit-reference-maps.md#stack-areas) use different bases.
The caller stores at that offset from its managed call-time SP. The
callee uses the complete FP-relative displacement, including the
32-byte header. Only the caller's outgoing area needs late resolution.

`x25` does not appear as an allocation constraint because it is not an
allocated value. Managed calls inherit the active thread context. Native-helper
lowering adds physical source `x25` to its argument shuffle when producing the
platform-ABI `x0` thread argument.

The ordinary GPR allocation set is `x0` through `x15`, followed by `x19`,
`x20`, `x22`, `x23`, `x24`, and `x26` through `x28`. Registers `x16` and `x17`
are backend scratch; `x18` is platform-reserved; `x21` and `x25` are fixed JIT
context; and `x29`, `x30`, and `sp` keep their architectural roles.

Mapped calls reserve every allocatable register at Late, including the
fixed result in `x0`. Every mapped call also clobbers the entire
[outgoing argument area](jit-reference-maps.md#outgoing-argument-locations)
at Late, including slots used only by larger calls. Alignment padding is
excluded. Polls and non-collecting native calls preserve the area.
The generic materializer schedules register shuffles and overflow stores.
The return constraints on `x22` and `x24` above describe interpreter
continuations. A direct compiled call takes no fixed `x24` input.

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

A graph containing a call or poll is non-leaf. After Core lowering,
the backend inserts MachineSSA instructions to save incoming `x30` in the compiled-return frame-header slot at function
entry and restore it immediately before each normal return. The save and
restores are explicit `MachineState` effects, not hidden emitter behavior. Leaf
graphs retain their prologue-free return shape. The initial pass does not
shrink-wrap this preservation.

The [AArch64 link-register preservation pass](../src/jit/aarch64_link_register_preservation.cpp)
accounts for both managed call forms, both native call forms, the
`BoxF64` stub and the poll slow path. The backend
supplies [operand locations and clobbers](../src/jit/aarch64_allocation_constraints.cpp)
for each lowering. The register allocator uses those constraints to decide
where to split and spill.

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
registers in the thread's idle transition register file, calls `box_float`
with `x0 = x25`, and restores the saved state including `d0`. This helper
can request GC but cannot collect, poll, raise or reenter. The saved words
are untraced. Introducing a safepoint here would require publishing and
repairing all live roots before resuming.

## Cross-Engine Calls

Cross-engine call entry uses this internal AArch64 transition state:

```text
x0..x7 = first eight adapted tagged parameters
x21    = committed callee managed frame pointer
x22    = callee interpreter entry PC
x23    = compiled entry address during interpreter entry
x24    = target CodeObject *
x25    = active ThreadState *
sp     = native platform stack pointer
x29    = native platform frame pointer
```

The interpreter binds into the canonical parameter slots of a disjoint
callee frame before invoking the thunk. The target `CodeObject` is the
authoritative source of logical arity, padded arity, bytecode entry, and
frame metadata.

When JIT code is published, a target helper uses that authoritative arity to
select one process-wide interpreter-entry thunk from the padded register-arity
family `0`, `2`, `4`, `6`, and `8`. `JitCodeObject` caches and validates the
selected thunk address. Logical odd and even arities share the same
pair-loading thunk. The compiler rejects arities greater than eight. Entry
checks eligibility and the thunk loads fixed parameter offsets.

A future direct JIT-to-interpreter call adapter would:

```text
establish space for the complete interpreter frame
place register and stacked arguments in canonical interpreter cells
install x24 as the current CodeObject
install x22 as the interpreter pc
publish the managed frame frontier
enter interpreter dispatch
```

The interpreter-to-JIT adapter is symmetric:

```text
retain the active ThreadState * in x25
retain the committed managed frame pointer in x21
install the interpreter PC in x22 and target CodeObject * in x24
load the selected fixed pairs of parameters into x0..x7
leave sp and x29 in native platform state
enter compiled code
```

Call adaptation remains arity-dependent in both engine directions. The
interpreter-to-JIT direction resolves that dependency once, when publication
selects the cached pair-loading thunk. A compiled call site may emit its known
register-to-canonical stores directly when doing so produces better code.

`x23` is the interpreter dispatch register. Immediately before tail-calling an
interpreter-to-JIT thunk, the call handler repurposes its `void *dispatch`
argument to carry the compiled entry address. The thunk consumes it before
loading Python arguments. Interpreter reentry reconstructs the active normal
or tracing dispatch table from `ThreadState`; dispatch is not persistent JIT
context.

## Entry And Exit Thunks

Cross-engine transitions use a small target-specific family of interpreter/JIT
entry-exit thunks. Each thunk installs the fixed generated-code context while
retaining the native stack discipline, then loads a fixed number of parameter
pairs with `ldp`. Compiled code is entered with a real AArch64 call so ordinary
successful returns use the hardware return-address predictor:

```text
interpreter call handler
    commit x21, x22, x24, and x25 for the callee
    replace x23 dispatch with the compiled entry address
    tail-call the arity-selected entry-exit thunk

interpreter-to-JIT entry-exit thunk
    save x30 on the native stack
    move x23 compiled entry to x17
    load the thunk's fixed parameter pairs into x0..x7
    blr compiled_entry

jit_return_label
    move the x0 JIT result to the x20 interpreter accumulator
    restore x30
    tail-branch to interpreter reentry
```

The standalone native execution harness calls a separate thunk through the
same six-argument `preserve_none` signature. The native compiler therefore owns
preservation of any host register state live across that call. The standalone
thunk receives the same x20-x25 entry state, saves only x30 across its
`blr compiled_entry`, and returns the x0 result directly to its native caller.
It is test and bring-up infrastructure, not the production interpreter entry
path.

A normal compiled Python return places the tagged result in `x0`, restores the
caller's interpreter state, and executes `ret` through the link register
established by the entry thunk's
`blr compiled_entry`. The hot call/return pair is therefore balanced:

```text
compiled normal return
    x0 = tagged result
    x22 = decode interpreter PC from [x21 + return_pc_offset]
    x24 = decode CodeObject * from [x21 + return_code_object_offset]
    x21 = decode managed frame pointer from [x21 + previous_fp_offset]
    ret
```

Generated Python functions are not public C ABI entry points. The entry-exit
thunk is the only ordinary caller of compiled code from native or hand-written
interpreter code. Compiled code can call supported trusted native handlers.
A Python call reached in compiled code exits at the call bytecode and resumes
in the interpreter. The thunk must be able to
distinguish an ordinary compiled result from any later explicit JIT-exit state,
but successful returns stay on the single-result path above.

## Side-Exit Register-Save Thunk

A compiled side exit branches to a target-specific side-exit register-save
thunk. That thunk captures enough compiled machine state for recovery, calls
the portable transition executor, installs the recovered interpreter state in
the interpreter's fixed registers, discards the entry thunk's native-stack
record, and tail-branches directly to interpreter reentry:

```text
compiled guard failure
    x16 = address of side-exit transition program
    x17 = available branch-materialization scratch
    b side_exit_register_save_thunk

side_exit_register_save_thunk
    save every allocator-visible compiled register in its architectural slot
    save x25 as the authoritative active ThreadState *
    save x21 as the authoritative managed frame pointer
    save the transition-program address from x16
    call the portable transition executor
    place the recovered accumulator, fp, pc, and CodeObject * in x20/x21/x22/x24
    retain the authoritative ThreadState * in x25
    discard the entry thunk's native-stack record
    tail-branch to interpreter reentry, which reloads dispatch from ThreadState
```

An ordinary compiled return still balances the entry thunk's
`blr compiled_entry` with `ret`. A side exit cannot use that ordinary result
path in the current implementation because it also returns a new interpreter
PC and `CodeObject *`. The side-exit thunk therefore removes the entry record
itself and resumes the interpreter directly.

A later refinement may restore the authoritative compiled-entry return address
before branching to the side-exit thunk, preserve it across the portable
transition call, and `ret` into the entry thunk's existing exit sequence. A
leaf still has that address in `x30`; a function that made a native call must
reload the entry value saved in its compiled-return frame-header slot. The
recovered accumulator would use `x0`, while recovered fixed interpreter state
would remain in `x21`/`x22`/`x24`/`x25`. That would balance the original `blr`
in the return-address predictor without changing the transition program or
interpreter reentry contract.

The native stack is already valid at a side exit. The thunk captures every
allocator-visible register before calling the portable C++ transition executor
through the platform ABI. Its register image uses architectural register
numbers, so transition operands do not depend on the allocation order. Fixed
`x25` gives the thunk immediate access to thread-owned transition state, while
fixed `x21` identifies the active managed frame. The executor returns recovered
interpreter state, which the thunk installs before tail reentry through the
compiled frame.

## Returns

Return transitions are arity-independent in both directions. A compiled
managed `Return` consumes its result, previous frame pointer, return
`CodeObject`, and return PC as explicit IR operands. Allocation places the
result in `x0`, the PC in `x22`, and the `CodeObject` in `x24`. The previous
frame pointer may remain in a register or canonical stack slot; emission
installs it in `x21` only after every other frame-relative input has been
materialized. An interpreter return carries the same result in the accumulator.
The return continuation recorded in the managed frame header selects the
required direction-specific adapter.

Exception propagation uses the existing managed frame and pending-exception
contracts rather than the ordinary result path.

## Safepoints and Side Exits

Interpreted `Enter` polls after initializing the frame. Compiled entry
bypasses that instruction. Today a request waits for a poll after return
or recovery. On a side exit, the transition executor restores the logical
frame state and clears below-FP padding and continuation slots omitted
from the snapshot before the interpreter can poll.

The [proposed compiled poll](jit-reference-maps.md#first-executable-poll)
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
- `x21` contains the current managed frame pointer throughout compiled
  execution. It is reserved machine context, not an allocator-visible value.
- `sp` and `x29` retain their native platform meanings throughout generated
  execution; no managed values, spills, or outgoing managed argument windows
  are placed on the native stack.
- Compiled arguments zero through seven use `x0` through `x7`; ordinary results
  use `x0`.
- `x22` and `x24` carry the interpreter PC and owning `CodeObject *` at
  compiled/interpreter boundaries.
- Interpreter-to-JIT entry reuses the interpreter's x21/x22/x24/x25 state
  directly; x23 temporarily carries the compiled entry address.
- Successful adaptation determines the callee arity before argument transport.
- Interpreter-to-JIT publication selects a `0`, `2`, `4`, `6`, or `8`
  pair-loading entry thunk from the target `CodeObject` arity and caches its
  address in `JitCodeObject`; entry does not decode arity.
- Return transitions do not depend on arity.
- Stack-passed compiled arguments are outside the current entry contract.
- The interpreter/JIT entry-exit thunk enters compiled code with a real call;
  ordinary successful compiled returns restore x21/x22/x24 and use
  `ret` back to that thunk.
- Generated Python functions are not directly callable through the public C
  ABI; native code enters them through the adapter.
- Side exits branch to a side-exit register-save thunk, capture compiled state,
  execute recovery, remove the entry thunk's native-stack record, and
  tail-branch directly to interpreter reentry with recovered fixed-register
  state.
- A side-exit thunk may call C++ only after capturing generated register state
  and publishing the managed frame and roots required by the native call.
- Side exits before call commitment reconstruct the original bytecode call
  state rather than the adapted JIT argument vector.
- Safepoints discover every live root regardless of whether its canonical home
  is current.
