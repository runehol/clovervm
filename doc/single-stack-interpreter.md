# A single stack for the CloverVM interpreter and JIT

| Field | Value |
|---|---|
| Document type | Design |
| Status | Accepted |
| Implementation | Interpreter calls and AArch64 JIT entries use the native stack in [#357](https://github.com/runehol/clovervm/pull/357). Incremental positional and explicit keyword allocation landed in [#437](https://github.com/runehol/clovervm/pull/437) and [#438](https://github.com/runehol/clovervm/pull/438). |
| Scope | One native stack for Python frames, C++ and any generated code on every supported platform, with AArch64 and x86-64 examples |
| Owning layers | The interpreter owns Python calls and dispatch. Assembly routines own physical stack transitions. The JIT owns compiled frames and recovery. The runtime owns exception search, native entry and root publication. |
| Validated against | Migration in [#357](https://github.com/runehol/clovervm/pull/357) and macOS ARM64 Debug and JIT Release at `494a8e30` (2027-01-01) |
| Supersedes | N/A |

Python frames, C++ helpers and compiled code share the native stack.
The [implementation plan](single-stack-implementation-plan.md) records
the completed migration and port checks. AArch64 executes compiled
polls and [guarded positional calls](jit-compiler-and-ir.md#guarded-positional-calls).
Exceptions can cross compiled callers to reach an interpreted handler.

**The callee owns its frame. The caller owns argument cleanup on both
AArch64 and x86-64.** The callee restores the caller FP and returns through
the machine return address. Interpreted callers reset SP from their
frame extent. Compiled callers reuse a fixed outgoing area at SP.
A compiled leaf can return without allocating a frame.
An interpreted caller normally uses two `musttail` transfers. Narrow fixed-arity hits fuse
reservation and copying in assembly, skipping the C++ binder.

```text
C++ opcode       Resolve the function and select the binding strategy
    musttail →   Reserve outgoing slots in assembly
    branch   →   Bind supplied arguments and defaults in C++
    musttail →   Call the target entry from the shared assembly stub
        ├─ Interpreted entry adopts the slots and builds the rest of the frame
        └─ JIT adapter loads registers and copies any overflow below its record
    return   →   Restore the caller's SP and resume at its bytecode continuation
```

| Decision | Owner | Result |
|---|---|---|
| How to bind arguments | Call-site cache | Reservation routine paired with a C++ binder |
| Which code to enter | Target code object | Interpreter entry or a compiled version's vector entry |
| How to resume the caller | Machine return address | Interpreter resume stub or compiled continuation |
| How to restore SP | Interpreter continuation or cross-engine adapter | Recover the caller’s SP independently of callee arity |

The [worked call](#one-aarch64-call-from-dispatch-to-return) follows both
execution paths. The [call convention](#interpreter-call-convention)
specifies the register assignments. The same machine records support
[stack walking](#stack-walking-and-collection) and
[exception unwinding](#exception-unwinding). The [implementation boundary](#implementation-boundary) separates live paths from planned extensions.

## Frame layout and dispatch

**FP points to the same two-word machine record in both execution
engines.** Stack arguments go above it. Each activation owns the storage
below FP. Every interpreted frame has a **six-word header** including
the machine record, bytecode state and a fixed continuation pair.
Compared with the [previous four-word header](https://github.com/runehol/clovervm/blob/7ed0c5400b6af1f55ead562030c73b86fcecf644/src/bytecode/code_object.h#L505-L509)
and optional pair, this costs 16 extra bytes only for interpreted frames
that previously omitted the pair.

| Slot | Interpreted frame | Framed JIT function |
|---|---|---|
| `fp[2]` and up | Parameter 0, parameter 1, …, then any padding | Argument 8 onward, then any padding for wide entry |
| `fp[1]` | Incoming machine return address | Incoming machine return address |
| `fp[0]` | Previous native FP | Previous native FP |
| `fp[-1]` | This activation's suspended bytecode PC | Available for spills |
| `fp[-2]` | This activation's tagged code object | Available for spills |
| `fp[-3]` | Tagged continuation kind or retry index | Available for spills |
| `fp[-4]` | Saved tagged operand | Available for spills |
| `fp[-5]` and down | Local 0, local 1, …, then temporaries and padding | Further spills as needed |

The interpreter entry stub initializes the machine record and bytecode
state, including an empty PC sentinel. `Enter` initializes both continuation
slots to `not_present` before its first poll. With `slots = fp - 3`, existing
continuations can still use `slots[0]` and `slots[-1]`.

An active frame gets its PC from the safepoint context. A suspended caller
keeps its continuation in its own `fp[-1]`. Ordinary call binders save it
after binding. For [implicit calls](#shared-three-register-calling-convention),
the opcode saves it before the first `musttail`, while it still has the
caller FP. The next call overwrites it. There is no clearing store on
return. The code object remains a tagged root throughout.

Compiled frames can omit all four interpreter-only words. A frameless leaf can also
omit the machine record. Materialize any missing state before publishing
an interpreted frame on a side exit. The examples assume stable bytecode
addresses. Moving bytecode would require PC repair or relative offsets.

### Bytecode registers are frame offsets

**A bytecode register number is its signed offset from the interpreter FP
in units of one `Value`.** The compiler emits that number directly. The
decoder sign-extends the operand, the handler accesses `fp[reg]`, and the
JIT uses the same offset for the corresponding interpreter snapshot slot.
The JIT allocator still assigns its own machine registers and spill slots.

| Bytecode value | Register number | Example |
|---|---:|---|
| Parameter `i` | `2 + i` | `p0` is +2, `p1` is +3 |
| Local `j` | `-5 - j` | `r0` is −5, `r1` is −6 |
| Temporary `k` | `-5 - n_locals - k` | With two locals the first temporary is `r2` at −7 |

The disassembler keeps the names `p0`, `r0` and so on. The six header
slots (−4 through +1) and alignment padding have no bytecode registers.
Adding a parameter leaves all existing local and temporary offsets intact.

Keep scope storage dense. Resolve each binding to a parameter or local
index and assign its signed register when generating bytecode. A scope
lookup that reports a missing name must be handled before forming a
register.

**All explicit bytecode register ranges consist of temporaries and
descend.** When an instruction names the first register of a range,
element `i` is always `first - i`, whether the opcode fixes the count or
an operand supplies it. This applies to reads and writes, including
argument windows, method pairs and the three outputs of `DictNextEntry`.
For example, three arguments starting at −7 occupy −7, −8 and −9 in
evaluation order. Binding copies them into the callee's +2, +3 and +4
slots in that order.

Single-register operands can still name parameters or locals. Instructions
that implicitly visit a frame region know its direction. For example,
`CallIntrinsic*` reads parameters upwards and `CopyFreeVars` initializes
locals downwards.

### Where C++ gives up the stack

An opcode handler may spill, establish a temporary frame and call helpers.
[Clang's `musttail`](https://clang.llvm.org/docs/AttributeReference.html#musttail)
ends the handler's local lifetimes and requires a tail transfer. With the
register-only dispatch ABI, the next routine must start at
the same stack frontier. A standalone assembly routine can then change SP.

On AArch64 the stack at an opcode boundary looks like this.

```text
Higher addresses
    Python parameters
    Machine record                         ← x21, also x29 at dispatch
    Bytecode state
    Continuation kind and saved operand
    Locals, temporaries and padding
    ────────────────────────────────────── ← sp at handler entry
    Optional Clang frame and spills
    ────────────────────────────────────── ← sp while calling a helper
    Native helper frames
Lower addresses
```

Clang owns the space below the handler's entry SP while it runs. Never
stage outgoing arguments there or pass pointers to C++ locals across a
tail transfer. Once assembly lowers SP the binder can spill below the
reserved area. This must work even for handlers that fail the
[frameless hot-path check](../tools/check_opcode_frames.py).

### Marking the interpreter boundary

When compiled A calls interpreted B, the adapter saves A's continuation.
B saves the adapter's return PC before installing a trapping marker for
opcode dispatch. A spilling C++ handler then saves B's FP together with
an interpreter PC. Without the marker the walker could skip B's roots.

| Frame record | Saved FP | Saved return address | Frame to scan |
|---|---|---|---|
| C++ opcode handler | B's FP | `cl_interpreter_marker` | Interpreted B |
| Interpreted B | Adapter FP | `cl_resume_jit_from_interpreter` | Skip adapter |
| Adapter | A's FP | Compiled continuation in A | Compiled A |

Install the marker in AArch64's `x30` or in the x86-64 handler's return
slot. Handler-to-handler tail transfers preserve it. Reinstall it when
dispatch resumes after a Python call, side exit or exception transfer.
While a Python callee runs, its genuine return address identifies the
suspended caller. The marker identifies an active interpreter underneath
C++ dispatch.

## One AArch64 call, from dispatch to return

Take an exact fixed-arity cache hit in `caller`, with both functions
interpreted.

```python
def add(a, b):
    return a + b

def caller(x, y):
    return add(x, y) * 2
```

### 1. Reserve and bind

The [guard](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L6095-L6123) succeeds. The
narrow call site has cached `reserve_fixed_2` and `receiver` is `not_present`.

```cpp
MUSTTAIL return cache.adaptation_entry(
    receiver, fp, pc, cache.function, std::bit_cast<CodeObject *>(&cache),
    thread);
```

The stub reads the signed register index of `x`. The preceding slot holds
`y`, so a paired load followed by a paired store in reverse register order
puts both arguments in parameter order. The store reserves 16 bytes.
The stub saves the next bytecode PC and jumps to the shared call stub.

```asm
reserve_fixed_2:
    ldrsb x9, [x22, #2]
    add   x9, x21, x9, lsl #3
    ldp   x11, x10, [x9, #-8]
    stp   x10, x11, [sp, #-16]!
    add   x22, x22, #5
    stur  x22, [x21, #-8]
    mov   x20, x23
    mov   x21, sp
    b     cl_interpreter_call
```

### 2. Call the selected entry

The shared stub loads the code object through [the function](../src/object_model/function.h)
and calls `CodeObject::interpreter_call_entry` unconditionally. This
executable pointer starts at `cl_interpreter_enter` on both native ports.
A compiled version can replace it with its vector entry. Both entries
accept the same bound argument vector. Closures sharing code share this
pointer and the tiering budget, while the accumulator carries the exact
function for this invocation.

The call-site cache selects argument adaptation. It never caches the
executable entry, so publishing compiled code leaves a valid binding plan
intact. Neither the call stub nor the interpreter entry stub checks the
tiering budget.

The sketches use symbolic offsets for plain Apple arm64, assume the thread
register survives and omit unwind directives.

```asm
interpreter_call:
    // Heap pointers already carry their tags in their addresses.
    ldr     x24, [x20, #function_code_object]
    ldr     x16, [x24, #interpreter_call_entry]
    blr     x16
.Lresume_interpreter:
    mov     x20, x0
    mov     x21, x29
    ldur    x24, [x29, #-16]       // Caller’s tagged CodeObject
    ldr     w10, [x24, #interpreter_below_fp_slots]
    sub     x11, x29, x10, lsl #3
    mov     sp, x11
    adr     x30, interpreter_marker
    b       op_resume_interpreter
```

The address immediately after `blr` identifies the suspended interpreter
caller. Either target returns its tagged result in `x0`. The resume stub
loads the caller's code object once and passes it to C++ re-entry, which
loads the saved bytecode PC and restores dispatch. A side exit supplies
the reconstructed frame, code object and accumulator to the same C++ entry
after installing the recovered SP and marker.

### 3. Adopt the argument area and enter the interpreter

Let `S` be the original caller SP, `P` the padded parameter count and `L`
the padded count of locals and temporaries. The machine record, bytecode
state and continuation pair each take 16 bytes.

```text
entry_sp = S - 8 * P
new_fp   = entry_sp - 16
new_sp   = new_fp - 32 - 8 * L
```

For `add`, FP is 32 bytes below the original SP. The parameters stay put.

```text
Higher addresses
    caller's lowest slot
    ─────────────────────────── old sp
    b                           new_fp[3]
    a                           new_fp[2]  ← first_bound_argument
    ─────────────────────────── entry sp after binding
    saved incoming x30          new_fp[1]
    previous x29                new_fp[0]  ← new x29
    add's suspended PC slot     new_fp[-1]
    add's tagged CodeObject     new_fp[-2]
    continuation kind or index  new_fp[-3]
    saved operand               new_fp[-4]
    add's locals and temporaries
    ─────────────────────────── new sp
Lower addresses
```

```asm
    // x21 points to the first argument. x24 describes add.
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    ldr     w10, [x24, #interpreter_below_fp_slots]
    sub     x11, x29, x10, lsl #3
    mov     sp, x11
    mov     x10, #2             // Empty PC sentinel
    stp     x24, x10, [x29, #-16]
    mov     x21, x29
    adr     x30, interpreter_marker
    b       op_enter_interpreter
```

Finalization guarantees that the first instruction is an unprefixed
`Enter`. The [C++ endpoint](../src/runtime/interpreter.cpp) loads
`code.data()` and runs the same inlined handler as ordinary dispatch.
Assembly needs no knowledge of the vector layout. Tracing starts at the
following bytecode, where the change of FP identifies the function entry.

The paired stores replace [header initialization](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L448-L472).
The function stays in the accumulator. [`Enter`](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L3492-L3515)
clears the `L` ordinary slots and the two continuation slots together
before [tiering and polling](#tiering-in-enter). Use a widened count of
`L + 2` starting at the new SP. The last cleared word is `fp[-3]`, even
when `L` is zero.

### 4. Return through the saved machine address

The interpreted callee drops its locals and header. Its arguments remain
above the machine record. The return stub needs neither the callee's code
object nor a parameter count.

```asm
op_return:
    mov     x0, x20
    mov     sp, x29
    ldp     x29, x30, [sp], #16
    ret
```

Here `ret` reaches `.Lresume_interpreter` with SP at `S - 8 * P`. For
`add` this is `S - 16`. The stub in step 2 computes the caller's original
low address in bytes from the restored FP.

```text
S = caller_fp - 8 * caller_code.interpreter_below_fp_slots
```

This works for zero arguments, odd arities with padding and calls whose
bound arity varies at runtime. Restore SP and the marker before the
[return safepoint poll](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L7373-L7385)
and dispatch to the multiplication. **Ordinary Python returns perform
no exception check.**

### If the same call enters compiled code

AArch64 vector entry passes the tagged target `Function` in `x20`.
Bound arguments start in `x0`. Only compiled bodies with free variables
consume the function. They track it while live and recover it for a side
exit at `CopyFreeVars`. Other bodies start with an empty logical accumulator
and can be called directly without setting `x20`. An indirect call still
needs the function for dispatch and possible interpreter entry.

The [vector adapter](aarch64-jit-calling-convention.md#entry-and-exit-thunks)
loads up to eight arguments into `x0` through `x7` and saves the interpreter
link below the original vector. For wider calls it pushes a copy of the
overflow arguments below that record. The two-argument `add` path uses
the shared call and return site shown here.

```asm
    ldr     x16, [x24, #CL_CODE_JIT_CALL_ENTRY]
    ldp     x0, x1, [sp]
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    b       Lcall_jit
Lcall_jit:
    blr     x16
cl_resume_interpreter_from_jit:
    mov     sp, x29
    ldp     x29, x30, [sp], #16
    ret
```

A compiled caller already supplies JIT arguments and bypasses this
adapter. When the selected body is interpreted, the reverse adapter
builds the full vector below its own saved FP and LR.

## Interpreter call convention

Both transfers use the [opcode signature](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L73-L103)
and its `preserve_none` calling convention so Clang can enforce `musttail`.
The [AArch64 register assignments](../src/jit/aarch64_jit_entry.S)
stay fixed while their contents change. The table shows ordinary calls.
[Implicit calls](#shared-three-register-calling-convention) change the first
transfer and rejoin the ordinary convention at the second.

| Register | C++ type | Opcode dispatch | First `musttail` to reservation | Second `musttail` to execution |
|---|---|---|---|---|
| `x20` | `Value` | Accumulator | Receiver or `not_present` | Tagged target function |
| `x21` | `Value *` | Frame pointer | Caller FP | Argument vector base, including for zero parameters |
| `x22` | `const uint8_t *` | Bytecode PC | Current instruction PC | Null |
| `x23` | `void *` | Dispatch table | Resolved `Function *` | Dispatch table |
| `x24` | `CodeObject *` | Active code | Borrowed cache pointer bits | Null |
| `x25` | `ThreadState *` | Active thread | Active thread | Active thread |

### Tiering in `Enter`

**The threshold invocation runs interpreted.** Once the assembly entry
has established the frame, the interpreter's `Enter` bytecode handler
runs these steps in order.

1. Clear locals, temporaries and the continuation pair. The frame is now
   ready for a stack walk.
2. When automatic tiering is enabled and the function is eligible, consume
   its remaining budget. On the transition to zero, call the compiler on
   the slow path with the initialized interpreter frame in place.
3. On success, retain the compiled version through `CodeObject::jit_code`,
   set `jit_call_entry` to its executable address, then publish the
   [vector thunk](aarch64-jit-calling-convention.md#entry-and-exit-thunks)
   in `interpreter_call_entry`. If compilation is declined, the budget is
   exhausted and both [entry points](aarch64-jit-calling-convention.md#cross-engine-calls)
   keep their initial targets.
4. Poll for a pending safepoint, then continue with the next bytecode.
   The current frame never transfers into the newly compiled body.

The native call stub loads the executable pointer from the code object.
The native entry adapter runs directly through the interpreter with a
zero budget.

With a budget of 100, the compiler sees feedback from calls 1–99. Call 100
publishes the entry before running its body. The next call through the
pointer can use it immediately, including a recursive call from that body.
Explicit publication also takes effect on the next call. Interpreter-only
builds use the same entry stub and omit the tiering check.

### Caller temporaries

[PR #437](https://github.com/runehol/clovervm/pull/437) adopted V8's
[incremental allocation](https://chromium.googlesource.com/v8/v8/+/refs/heads/main/src/interpreter/bytecode-generator.cc#9372)
for positional calls. [PR #438](https://github.com/runehol/clovervm/pull/438)
extended it to explicit keywords. The [compiler](https://github.com/runehol/clovervm/blob/7ed0c5400b6af1f55ead562030c73b86fcecf644/src/compiler/codegen.cpp#L1774-L1834)
saves the callable and any method receiver slot, then appends each result
to a descending range. Positional values come first, followed by keyword
values in source order. The bytecode addresses the two spans separately.
Evaluating each argument requires no adjustment to SP.

For `f(a, g(b, h(c, d)), e)`, nested calls reuse slots that the outer
call has yet to claim. Reading from high to low addresses and showing
only positional argument temporaries gives the following sequence.

| About to call | Live argument temporaries |
|---|---|
| `h` | `a`, `b`, `c`, `d` |
| `g` | `a`, `b`, result of `h` |
| `f` | `a`, result of `g`, `e` |

The source range no longer needs frame alignment or a position at the
top of the temporary stack. Frame alignment still applies. An empty
positional range can use the callable as its bytecode operand.
Expanded calls retain their containers and evaluation order. Removing the unused outgoing register
shortened `CallExpanded` and `CallMethodExpanded` from five bytes to four.

### Outgoing parameters

Once the function is known, reservation claims aligned native stack space.
Binding reads descending temporaries and writes ascending parameter slots.
The interpreter adopts them in place. The AArch64 vector adapter keeps
the vector above its record and copies arguments to the JIT locations.

### Resolve and select the reservation entry

Finish iterable expansion, mapping callbacks, string-subclass normalization
and callable resolution before reservation. Reload any values repaired
during re-entry. The function fixes the number of bound parameters,
including parameters with defaults, `*args` and `**kwargs`. Keep the actual
function because two closures can share code.

At [cache construction](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L1304-L1339), use
the guarded call shape and receiver-adjusted arity to select a reservation
entry. Expanded calls also validate the dynamic arguments on hits.

Every reservation stub receives the resolved function in `x23` (`r15`).
It can read `call_signature.function.argument_bytes` directly, independent
of the cache layout. Code-object finalization computes the padded byte
count, which the function copies with its signature.

For cached positional, explicit keyword and expanded calls, `x24` (`rdi`)
borrows the caller-owned cache as opaque pointer bits. Keyword and expanded
binders recover their plans with `std::bit_cast`. The positional binder
needs only the function. All three recover the caller's code object from
`fp[-2]` using the explicit FP in `x21` (`r13`), even when Clang creates
a native frame. Never pass a pointer to a handler's local plan across
`musttail`.

The positional cache occupies 48 bytes. Keyword and expanded caches each
occupy 56 bytes. GC traces the function and guard references. The native
entry encodes the binding strategy. Expanded calls guard method receiver
presence as well as the target. Only an exact `(*args, **kwargs)` signature without a receiver
can take both containers directly. The general entry requires a plan
validated against positional count and ordered keyword names before the
first tail call.

Uncached calls can use a generic entry. Revalidate dynamic keyword plans
and keep temporary expanded-call plans separate from guarded cache entries.

### Reserve after resolution, before binding

**Every interpreted caller reserves the padded parameter area**, including
exact positional hits. A call `f(1)` to `def f(a, b=2, c=3)` needs three
slots and one padding word on AArch64. Even when counts match, the source
slots can be in the middle of the caller's frame.

**Reverse the physical order during binding.** For an exact positional
call without a separate receiver, `src` points to the first argument at
the high end of the source range. Copy `args[i] = src[-i]` with a signed
index. This preserves argument order in one pass. For adapted calls,
write each value directly to its bound destination, including the
receiver, defaults, `*args` and `**kwargs`.

For `N` bound parameters and `P` padded slots, reservation computes
`args = caller_low - P` from the caller's fixed extent, independent of
Clang's spills. Generic reservation leaves the slots untouched. The fused
fixed-arity entries reserve and copy in one step. For odd arities the alignment
word at `args[N]` has unspecified contents. Exclude it from binding,
snapshots and root scans. A paired AArch64 load may read that word into
an unused argument register.

For zero parameters, reservation returns `caller_low` unchanged and writes
nothing. The empty vector still identifies where to build the frame.
On the native stack, a zero-slot reservation leaves SP unchanged.

The caller saves its bytecode continuation in its own frame before
giving up the FP register. The second `musttail` passes the tagged
function, argument vector, null PC, active dispatch table, null code
object and thread to `cl_interpreter_call`. The stub loads the code
object from the function and calls its executable entry. A framed
callee saves the previous FP and machine return address.

| Consumer | Location of bound parameter i |
|---|---|
| Interpreted callee | `fp[2 + i]` |
| AArch64 vector entry | `sp + 8 * i` |
| x86-64 System V vector entry | `rsp + 8 + 8 * i` past the machine return PC |
| Native consumer of bound values | `args[i]` |

This order also suits a native interface modeled on
[CPython vectorcall](https://docs.python.org/3/c-api/call.html#the-vectorcall-protocol).
A native target accepting bound values can read the array directly.
A target expecting the original call needs positional arguments followed
by keyword values, with keyword names supplied separately. Preserve that
information before binding. For example, the bound vector `[1, 2, 3]`
alone cannot tell a native target which defaults the caller omitted.

The [binding paths](function-call-adaptation.md) must guarantee **no Python
re-entry or serviced safepoint from reservation through consumption**.
Validate expanded argument containers before reservation. The uncached
binder builds its one-shot plan after reservation and can report an
argument error with the outgoing area still reserved.
[Expanded binding](../src/runtime/expanded_call.cpp)
can request collection while allocating the `*args` tuple or `**kwargs`
dictionary. Compilation can also leave a request pending.

**Pending collection does not affect tier selection.** No call instruction,
reservation stub, binder or transfer stub services a safepoint. Interpreted
entry polls after initialization and any compilation. AArch64 polls at
[loop jumps](jit-reference-maps.md#first-executable-poll) before testing
the condition. The interpreter polls on return or side exit with its frame restored
and the result in the accumulator.

[MachineSSA lowering](jit-reference-maps.md#compiled-entry-polls) adds a poll
at compiled entry when the optimized body can call
managed code, including through a helper that can re-enter Python. Use
the existing pending flag and mapped poll once the frame is walkable.
This covers recursive descent. Boxing and bounded, non-reentrant native
helpers alone do not require an entry poll. Allocation can leave a request
pending until the next poll.

Keep backedge polls in every loop, including loops that call only
poll-free leaves. Omit compiled return polls. A chain of returns without
further calls or loops can unwind only the frames already on the stack.
This bounds the number of returns, but a request made during unwinding
can still wait until the next poll. Interpreter resume polls stay in place.

After validation, fill the reserved slots from the source operands,
defaults, `*args` and `**kwargs`. Both binder paths tag the resolved
function and reload the active dispatch table pointer
from [ThreadState](../src/runtime/thread_state.h). Switching tracing selects
the table once. The error path also needs the active table.

The target signature gives the logical argument count. Passing a known
count explicitly is optional. Interpreter-only ports always use the
generic interpreted entry.

Once [stack limits](https://github.com/runehol/clovervm/issues/450) are in place,
a reservation failure must restore the caller's original SP and propagate
using the instruction PC still in `x22`. For an entry failure, account for
any machine return already pushed. Only the saved continuation is then
guaranteed. Its preceding byte locates the protected range. Recovering an
exact instruction start for error reporting remains open.

### A shared list of reservation entries

The [reservation list](../src/runtime/call_reservation.def) spells out
the assembly labels and their C++ binders. Eight pairs cover cached
positional, keyword and expanded calls. Three implicit pairs share the
register convention below. Three more ordinary entries cover uncached
keyword and expanded plans and the four-argument `AddCallKeyword` helper.

Uncached resolution can run Python. Resolve once before the first tail
call and pass the function and optional receiver on to the binder.
Positional calls reuse the ordinary positional entry. For keyword and
expanded calls, validate and apply the temporary plan in the same handler.
The original PC and FP stay available on failure. The catch stub restores SP even if validation fails before any
argument slots are written.

The interpreter declares both sides with C linkage and the six-argument
handler convention. CMake selects the [AArch64](../src/runtime/aarch64_interpreter.S)
or [x86-64](../src/runtime/x86_64_interpreter.S) implementation.
The `reserve` and `reserve_implicit` macros branch directly to the named
binder. Ordinary reservation stubs preserve all six inputs. Each implicit
stub replaces the PC with the destination pointer on success.

For narrow `CallPositional` with zero through four arguments, a fixed-arity
plan and no inserted receiver, cache population selects `reserve_fixed_0`
through `reserve_fixed_4`. These entries fuse reservation and copying.
They all map back to `FixedArity`. A call supplying every defaulted
parameter can qualify. A call needing a default filled in cannot.
The zero-argument entry saves the continuation without reading an argument.
Both tiers receive the same vector, with padding left untouched.

### Prepared calls

`CallPrepared function_constant, first_arg, count` invokes a known function
with one value per parameter. Class bodies receive their hidden name and
bases this way. Generated thunks can forward a receiver, defaults and packed
`*args` and `**kwargs` without adapting them a second time.

The opcode selects the fixed positional binder directly. It passes the
function in `x23`, a null cache in `x24` and no implicit receiver. The binder
decodes the source range and instruction length from the PC, copies descending
temporaries into ascending parameters and uses ordinary tier selection.
It uses the generic fixed reservation stub, including for narrow operands.

### Shared three-register calling convention

Managed operators, truth tests and descriptor getters share three
implicit binders for zero to three supplied positional arguments.
The opcode resolves the function, reloads operands
after any re-entry, applies reflection and receiver binding, and validates
the supplied arity. It saves the retry or completion state and writes the
bytecode continuation to the caller's `fp[-1]` **before the first
`musttail`**. The binder never needs to decode the originating instruction.

The caller selects `fixed`, `defaults` or `full` from the operator cache
entry or descriptor plan. Getters resolved dynamically select the
adaptation during validation. The branch target carries that choice across
the tail call, so the binder can specialize positional binding at compile
time without spending a register on the adaptation.

The selected `reserve_implicit_*` stub reserves the vector and passes
its address in `x22` to the matching `op_bind_implicit_*`. The binder
tail-calls `cl_interpreter_call` like an ordinary positional call.

Pack the supplied arguments left to right. Fill unused trailing slots with
`Value::not_present()` (shown as —). Python `None` counts as a supplied
argument. Omit an unbound receiver and shift the remaining arguments left.

| Call | `x20` | `x21` | `x24` |
|---|---|---|---|
| Unary or truth test with receiver | operand | — | — |
| Unary without receiver | — | — | — |
| Binary or immediate | left | right | — |
| Reflected binary | right | left | — |
| Membership | container | needle | — |
| Ternary power | base | exponent | modulus |
| Instance or metaclass getter | descriptor | object | type(object) |
| Class-object getter | descriptor | `None` | class |
| Exact property getter | object | — | — |
| Property getter with its own receiver | getter receiver | object | — |

For example, a fixed-arity bound reflected call transfers `(right, left)`.
The opcode has already saved the caller's continuation. The original
instruction PC, including any width prefix, remains in `x22`.

```cpp
MUSTTAIL return reserve_implicit_fixed(
    right, std::bit_cast<Value *>(left), pc, function,
    std::bit_cast<CodeObject *>(Value::not_present()), thread);
```

| AArch64 | x86-64 | At reservation | At binder entry |
|---|---|---|---|
| `x20` | `r12` | Argument 0 | Unchanged |
| `x21` | `r13` | Argument 1 as `Value *` bits | Unchanged |
| `x22` | `r14` | Original instruction PC | Reserved vector base |
| `x23` | `r15` | Resolved `Function *` | Unchanged |
| `x24` | `rdi` | Argument 2 as `CodeObject *` bits | Unchanged |
| `x25` | `rsi` | Thread | Unchanged |

The two pointer slots carry opaque bits. Recover them with
`std::bit_cast<Value>` and never dereference them. The
[ABI probe](single-stack-implementation-plan.md#tagged-operand-probe)
checks this transport. The machine FP still identifies the caller and
its code object lives at `fp[-2]`.

The stub reserves the precomputed `argument_bytes` from the resolved function,
including space for defaults and variadic parameters. Only after reservation
succeeds does it replace `x22` with the vector base, including for zero
parameters. This gives C++ the destination independently of Clang's spills.

The binder counts the supplied values from the trailing sentinels and uses
the existing positional adaptation rules to fill the vector. Binding is
infallible after validation. Packing `*args` or `**kwargs` may request a
collection but cannot service one or re-enter Python. The binder then
makes the ordinary second `musttail` with the tagged function in `x20`,
the vector in `x21`, active dispatch in `x23`, and null PC and code slots.
Tier selection stays in the shared call path.

**Operators.** Select operand order once, including for uncached calls.
Decode immediates before transfer. For reflected ternary power, exchange
the first two operands and keep the modulus last.

The binding continuation and the bytecode continuation serve different
purposes. Before replacing the accumulator, preserve the
[retry index and operand](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L2208-L2220)
where a `NotImplemented` check requires them. On retry, use the
[original instruction and saved operand](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L2824-L2846)
after any re-entry. The accumulator may now contain `NotImplemented`.
Save the correct retry or completion PC when suspending the caller.
Do not assume all operator instructions have retry slots.

**Truthiness.** Keep the caller's [existing continuation pair](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L4934-L4942).
Before the first `musttail`, save the tagged result kind in `slots[0]`
and the original operand in the scanned `slots[-1]` for short-circuit
jumps, even if the target takes no receiver. Otherwise store `not_present`
in `slots[-1]`. Resume at the bundled [truthiness continuation](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L5082-L5111).
Validate the result using the saved kind and attribute errors to the
original conversion. For `x or y`, if `x.__len__()` returns 1, reload
and return the original `x` even after a moving collection. The same
integer result from `x.__bool__()` raises `TypeError`.

**Descriptors.** Construct the [getter arguments](../src/object_model/attr.cpp)
once before transfer. Preserve `FinishLoadMethod` where required. An exact
property passes the resolved getter's optional receiver followed by the
object being accessed.

**Other paths.** Trusted native handlers keep their existing dispatch.
A [callable `__get__`](../tests/python/descriptor_callable_composition.py#L1-L16)
can require its own receiver plus three descriptor arguments. Keep that
case on generic native re-entry. `CallSpecialMethod3` can pass four values
to `__exit__` including the manager. Its arguments already occupy caller
slots, so use the ordinary positional path.

Keyword merge and iterable conversion helpers use the implicit entries.
The general-dictionary fallback for `AddCallKeyword` takes the callable,
destination, key and value. It passes the key in the accumulator and
reloads the other three operands from caller slots.

## JIT frames and recovery

The [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp) decides frame
setup after register allocation and materialization. Stack accesses, polls,
calls that clobber LR and side exits require a frame record. A frameless leaf leaves
FP and the incoming link intact. The [vector entry and side-exit thunks](../src/jit/aarch64_jit_entry.S)
use the same machine stack as the interpreter.

[FrameLayout](../src/jit/frame_layout.cpp) projects incoming arguments,
spills and outgoing arguments into FP-relative offsets. A compiled
caller reserves the largest outgoing area once. A compiled return,
an interpreter adapter return and a side-exit return all restore the
same call-time SP. The [exact continuation](jit-reference-maps.md#managed-call-continuations)
needs no additional frame adjustment.

### Side exits with different frame pointers

**Express JIT spill slots relative to the destination interpreter FP when
generating the [transition program](jit-transition-program.md).** Both
frame layouts are known at compile time. Translate stack sources before
[ordering parallel moves](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/transition_program_emitter.cpp#L121-L156).
Interpreter destinations already use that base, so the planner sees
physical overlaps and the [executor](../src/jit/transition_executor.cpp)
still needs only one frame pointer.

```text
delta_bytes = JIT_FP - interpreter_FP
source_slot = (jit_spill_offset_bytes + delta_bytes) / sizeof(Value)
```

For two arguments and compiled entry SP `S`, the compiled FP is
`S - 16`. The recovered interpreter FP is `S - 48`, four slots lower.
A spill at compiled `fp[-3]` overlaps recovered `fp[1]`. The
[transition emitter](../src/jit/transition_program_emitter.cpp) leaves the
two machine slots for the thunk to install after the last spill read.
[Location conversion](../src/jit/aarch64_transition.cpp) checks the
rebased signed 16-bit slot offset. The thunk keeps SP below both frames
until the executor returns the accumulator.

A side exit always preserves the compiled FP/LR record as an adapter.
When the original caller was interpreted, the chain looks like this.

| Frame, youngest first | Saved return PC |
|---|---|
| Recovered interpreter frame | `cl_resume_jit_from_side_exit` |
| Preserved compiled record | `cl_resume_interpreter_from_jit` |
| Interpreter-to-JIT adapter | `cl_interpreter_resume` |

The [side-exit thunk](aarch64-jit-calling-convention.md#side-exit-register-save-thunk)
uses a real call to obtain the first link. Both adapters run their
return sequences. If the original caller was compiled, the preserved
record instead leads directly to its mapped continuation.

### Addressing JIT spills from SP

The JIT uses `x29` as both the native and compiled frame pointer, freeing
`x21` for allocation. A fixed SP below the aligned spill area could give
the backend a second addressing base.

The [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp)
checks direct stack accesses against the managed FP. The
[address encoder](../src/jit/aarch64_assembler.cpp) has two useful
forms for individual 64-bit integer and floating-point loads and stores.

| Addressing form | Immediate | Reach for aligned eight-byte slots |
|---|---|---|
| Negative from FP, unscaled | Signed 9-bit byte displacement | −256 through −8 bytes, 32 slots below FP |
| Nonnegative from SP, scaled | Unsigned 12-bit slot index | 0 through 32,760 bytes, 4,096 slots from SP |

For example, the 33rd consecutive eight-byte spill at `FP - 264` already
falls outside the negative range. With 272 bytes reserved below FP, that
same slot is at `SP + 8` and fits a single `ldr x0, [sp, #8]`.

Keep the allocator's JIT-FP-relative byte offsets. For ordinary compiled
loads and stores, compute the SP displacement once the physical frame size
is final. This calculation is independent of side-exit rebasing.

```text
extent_bytes = FP - SP
sp_offset_bytes = extent_bytes + fp_offset_bytes
```

Include padding, recovery space and any temporary outgoing area in the
actual displacement. Share the calculation between the encodability check
and emission, including direct stack operands such as `BoxF64`. Test the
limits of both bases and accesses outside both ranges.

## Stack walking and collection

Start with a verified native frame chain. Recursive callbacks extend the
same chain without a separate thread-state update on every native call.

### Outermost and recursive VM entry

On each architecture, expand the same assembly macro twice. Each stub
has its own setup, machine call into the interpreter and teardown. Label
the instruction immediately after each call.

| C++ selects | Saved return PC | Walker action |
|---|---|---|
| `cl_outermost_entry` | `cl_outermost_return` | Stop before following the link into the host. |
| `cl_recursive_entry` | `cl_recursive_return` | Continue through the native frames to the suspended Python caller. |

`ThreadState` holds a `uint64_t managed_entry_depth_ = 0;` counter.
It counts outstanding calls from native code into managed code. A
`ManagedEntryScope` increments it on construction and decrements it on
destruction, including exceptional returns. Before constructing the scope,
`run_interpreter` selects the outermost stub at depth zero and the recursive
stub at any greater depth. The scope
stays alive across the call. Managed-to-managed calls and transitions
between the interpreter and JIT leave the depth unchanged.

Neither stub branches on the depth. The walker compares the saved PC
directly with `cl_outermost_return`. The two return addresses must remain
distinct in the linked binary, even when the stub bodies are identical.

### Publishing a suspended stack

Each `ThreadState` can publish one [`NativeStackWalk`](../src/runtime/native_stack.h)
containing the starting FP, machine PC and a lower bound derived from
the capture frame. Publication requires no OS stack query.
Interpreter and native polls share one slow path.

```cpp
NOINLINE void ThreadState::service_safepoint()
{
    StackWalkScope publication(this);
    NoActiveThreadScope no_active_thread;
    machine->complete_safepoint();
}
```

When `managed_entry_depth_ != 0`, `StackWalkScope` captures the native
chain and publishes it before collection. The walker finds the interpreter
through its marker. At depth zero, service the poll
with no published walk.

**Every referenced frame must stay live until the scope clears the walk.**
Start in `service_safepoint()` or a surviving caller. A constructor that
calls `from_native_safepoint()` must inline into the servicing frame,
otherwise the captured walk could point into an expired constructor frame.
Clear the walk on every exit before the servicing frame returns.

At a committed interpreter poll, put the accumulator in a `StackRoot<>`
before calling the shared slow path. The scanner visits the code object at
`fp[-2]`. The bytecode PC stays with the handler for resumption and testing.
After the scope clears the walk, reload the repaired accumulator from its root.

The collector enumerates all thread states. For each, scan its published
walk if present and visit registered native roots and persistent roots
independently. An idle thread has no walk. Clearing the active thread-local
pointer during collection does not affect this enumeration.

Future GIL release can use the same scope across suspension. Publish before
releasing the lock, keep the suspended frames and roots stable for scanning
and repair, and clear the walk only after reacquiring the lock. Threading
must synchronize publication and root access with collection.

### Walking from a safepoint

1. Start with the published native FP and machine PC. Include any
   intervening native helper frames.
2. Read each saved FP and return PC together. They describe the **caller**.
   Check record alignment and require each caller FP to advance by at
   least one machine frame record.
3. After visiting the current frame, stop if its saved return PC is
   `cl_outermost_return`. Otherwise classify the caller by that PC and
   continue. A broken chain makes precise collection unsafe.

Defer the defensive upper-bound check until stack exhaustion handling.
For now, a corrupt link can pass the alignment and progress checks and
still point outside the stack. The saved return PC determines where a
valid walk ends.

| Caller identified by the return site | How to scan it |
|---|---|
| `interpreter_marker` or known interpreter resume site | Visit the code object at `fp[-2]` and saved operand at `fp[-4]`. Use the code object's layout to scan parameters, locals and temporaries. Skip the machine record, raw PC and immediate kind or index. |
| [Cross-engine adapter](../src/runtime/native_stack.h) | Follow the saved link. The adapter has no independent live roots. |
| Compiled call site | Look up the machine PC, mark the exact `JitCodeObject` live and visit the writable root locations in that version's reference map. |
| Native code | Follow the native chain without treating arbitrary spills as tagged values. Visit [registered native roots](native-rooting-policies.md) independently. |

Verify that every collecting path exposes the marked boundary or supplies
explicit safepoint metadata, including paths where Clang omits a frame
record. Reload repaired values after re-entry.

### Lifetime of compiled code

Each [`JitCodeObject`](../src/jit/jit_code_object.h) owns a frame layout
and a [return-PC reference map table](../src/runtime/reference_map_table.h).
The table identifies roots within a known version. The [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp)
binds maps for polls and managed calls. Mapped native calls remain unsupported.

The [VM lookup](jit-reference-map-lookup.md) returns the exact owner
with the map. The index and cache hold borrowed pointers.
**Each active compiled frame roots that exact
`JitCodeObject`.** Use the current safepoint PC for the top
compiled frame and the saved return PC for each suspended compiled caller.
Mark that version even when the reference map contains no live values.
This requires no dedicated frame slot.

The [JIT scanner](../src/jit/jit_code_object.h) traces the stable source
`CodeObject` used for interpreter recovery alongside the tagged pool
constants. Synthetic code can omit the source. The
[`CodeObject` scanner](../src/bytecode/code_object_strong_slots.h)
retains the installed version. [Lifetime tests](../tests/test_jit_code_object.cpp)
verify that the collector can reclaim the unreachable cycle.

**Each compiled caller strongly references the exact `JitCodeObject`
targeted by each direct call.** The caller's tagged pool retains version
A even if the source publishes a different version B. The
[lifetime test](../tests/test_aarch64_execution.cpp) compiles A privately, publishes
B and verifies that A and its poll map disappear after the last caller dies.

[Publication](../src/bytecode/code_object.cpp) currently requires an empty
`jit_code` slot. In `SuspendedCallerKeepsReplacedVersionAlive` the fixture
clears that slot and immediately installs B while A is suspended in an
interpreted callback. The stack alone keeps A alive. Its saved PC selects
A’s map, A returns a relocated value, and the next collection reclaims A.
Production code still publishes only once.

### Native calls and callbacks

Compiled code can call a native helper below its fixed frame using the
platform ABI. Preserve live values across clobbers and LR across nested
calls. A tagged spill needs a root description if the helper can collect.

When a helper calls back into Python, the entry adapter allocates from
the helper's current native SP. Keep a real native call into the adapter
so its continuation owns the return to C++. On success or exception,
popping the callback and adapter frames restores the helper's SP. There
is no separate managed stack position to save or restore. A subsequent
collection finds the outer Python activation through the native frame
chain and visits registered native roots independently.

[`ReturnToNative` and `ReturnExceptionMarkerToNative`](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L7432-L7455)
already distinguish normal and exceptional exits. Under marked dispatch
both must tail-transfer to an epilogue that restores the adapter's genuine
return address before returning to C++. The exception marker
belongs at that boundary. Python exceptions must give the native caller a
chance to run cleanup and propagate pending state before an outer Python
handler is considered.

### Where native walking is reliable

Check that `[rbp]` and `[rbp + 8]` on x86-64 provide the same pair as
`[x29]` and `[x29 + 8]` on AArch64. Preserve frame pointers in controlled
native code (`-fno-omit-frame-pointer` with Clang) and inspect generated
records. A frameless leaf must expose its roots before it can collect.

Both ports require the [native callback frame chain](clover-c-api.md#frame-pointers-and-native-callbacks)
to remain walkable. Defer adapters until a library needs to call back
through frames that cannot meet this requirement. A future adapter could
save the suspended managed FP and scan PC before entering the library,
link to the previous record for recursive entry and restore it on exit.
The walker could then skip the opaque frames.

## Exception unwinding

[Exception search](../src/runtime/interpreter.cpp) starts with the
raising interpreted frame. At each interpreted frame it tests the byte
before the continuation against the bytecode exception table. That byte
belongs to the raising or suspended instruction even for wide operands.

When there is no local handler, the search follows saved frame pointers
and classifies each return PC using the VM. It skips both kinds of adapter
and any compiled callers until it finds the next interpreted frame.
Compiled calls covered by a local handler exit **before** invocation, so
skipping a compiled frame cannot bypass a handler. The native entry
adapter catches an escaping exception before search reaches C++.

### Interpreted catch transfer

[`ExceptionalTarget::discarded_frames`](../src/runtime/exception_handling.h)
counts every machine call discarded along the way, including each adapter
call. A handler in the raising frame has count zero. The catching frame
keeps its incoming return address. Synthetic markers add nothing to the
count. The real `bl` during side-exit recovery accounts for the extra
adapter return even when two adapters are adjacent.

The x86-64 interpreter uses this count when adjusting an active shadow
stack. AArch64 catch transfer does not yet adjust a Guarded Control Stack.

The tail transfer uses the opcode convention. The accumulator register
(`x20` or `r12`) carries the raw count. The other arguments are the target
FP, handler bytecode PC, dispatch table, target code object and thread.
The handler PC takes precedence over the frame's saved normal continuation.

`cl_interpreter_catch` first adjusts the x86-64 shadow
stack if active, installs the target FP and shares SP and marker restoration
with normal resume. It jumps to `op_dispatch_catch`, which replaces the
raw count with `None` before dispatch so the accumulator holds a valid tagged
value. Handler bytecode cannot rely on the incoming accumulator. The
exception stays in `ThreadState`.

### Exceptional side exits

This is the proposed extension for calls that execute under a local
handler in compiled code. **The raising instruction owns the exceptional
snapshot.** At compilation
time, use the [bytecode exception table](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/bytecode/code_object.h#L706-L717)
to find the local handler PC. Capture the interpreter state required at
that entry for each operation that can raise or propagate an exception
there. This includes explicit raises, Python calls and any future native
handler calls that can raise. A guard that exits before the operation
executes can simply resume at the original bytecode.

```python
def f(x, a, b, g):
    try:
        x = a + b
        return g(x)
    except ValueError:
        return x
```

If the addition raises, the assignment has yet to happen. If the call
raises, the handler sees the new `x`. Both sites target the same handler
PC but need different recovery inputs. Even identical values can occupy
different physical locations at the two sites.

Lower each snapshot to [side-exit arguments](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/machine_ssa_lowering.cpp#L163-L198)
on its instruction. This makes handler-only uses visible to allocation
without adding a control-flow edge to a compiled handler.

Combine the existing [Late use](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/aarch64_allocation_constraints.cpp#L337-L350)
for recovery with the [mapped-call clobbers](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/aarch64_allocation_constraints.cpp#L185-L214).
The result occupies `x0`. The call clobbers the remaining allocatable
registers and outgoing argument slots. A value needed by the handler must
therefore survive elsewhere, for example in a spill slot. Include tagged
spills in the reference map even if only the handler reads them.

Initially the PC lookup selects a transition program. Reconstruct the
interpreter frame and enter the handler with the exception still pending.
The handler performs Python exception matching and cleanup. Never replay
the raising operation. An explicit raise can select its exit directly.

### Deferred decision on call operands

For calls that need local exceptional recovery, compiled code exits
**before** the call and lets the interpreter execute it once.

When adding that support, decide how a call instruction separates its
variable-length [call arguments](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/instruction.def#L462-L496)
from its recovery operands. Today [side-exit arguments](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/instruction.cpp#L109-L116)
start immediately after the fixed operands, where the call arguments
also begin. In `g(a)` with a handler that reads `x`, the allocator must
treat `a` as an Early argument and `x` as a Late recovery use without
counting `x` toward the call's arity.

### Future compiled landing pads

Later the same lookup could select either a transition thunk or a
generated landing pad. Give the [compiled handler](../src/jit/core_bytecode_translator.cpp)
an entry contract for its live parameters. Each pad resolves parallel
moves and conversions from one source's allocated snapshot into that
contract, then branches to the shared handler. Retain interpreter recovery
when conversions cannot be guaranteed.

## Platform requirements

**Do not check for interpreter recovery space at each compiled entry.**
Allocate only the compiled frame. If a side exit or exception requires a
larger interpreter frame, grow the native stack as needed during recovery.

Native stack exhaustion and large-frame probing are open in [#450](https://github.com/runehol/clovervm/issues/450). Account
for platform stack limits, guard pages and required stack probing. A
Python recursion limit can bound call depth, but frame sizes vary. How
to preserve enough space for cleanup near the native limit remains open.
When obtaining platform stack limits, revisit using the upper bound to
reject out-of-range frame records before reading them.

After #450, [combine the compiled entry poll with the stack limit check](https://github.com/runehol/clovervm/issues/452).
A pending request raises the effective stack limit so the next entry takes
the slow path. The real limit distinguishes stack exhaustion from a request.
Loop backedges continue to check the pending flag.

### Apple Silicon and other AArch64 targets

Under Apple's [arm64 ABI](https://developer.apple.com/documentation/xcode/writing-arm64-code-for-apple-platforms),
`x29` must address a valid frame record. Check that property throughout
entry, exit and re-entry, including the code visible to asynchronous stack
walkers.

[Pointer authentication](https://clang.llvm.org/docs/PointerAuthentication.html)
on arm64e signs a saved return address with the IB key and entry SP.
Discarding frames needs no separate PAC stack adjustment. The surviving
link must be authenticated with its original signing context.

Arm's [Guarded Control Stack](https://docs.kernel.org/arch/arm64/gcs.html)
is a distinct feature. Where enabled, it adds protected return records that
must stay synchronized across nonlocal transfers. Do not infer GCS
enablement from PAC support.

### x86-64

`call` puts the genuine return PC exactly where the frame record needs
it. Interpreted and framed compiled entries can start with the same two
instructions. The interpreter uses the full below-FP slot count and
installs the dispatch marker below that area.

```asm
    push    rbp
    mov     rbp, rsp
    mov     ecx, [rdi + interpreter_below_fp_slots]
    neg     rcx
    lea     rsp, [rbp + rcx*8]
    mov     [rbp - 16], rdi
    mov     qword ptr [rbp - 8], 2
    mov     r13, rbp
    lea     r11, [rip + interpreter_marker]
    push    r11
    jmp     op_enter_interpreter
```

If the C++ handler establishes its own frame, its prologue pairs the
interpreter FP with the marker.

Under the [System V ABI](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/low-level-sys-info.tex),
let `S` be the 16-byte-aligned low end of the caller's managed slots.
For `P` padded argument slots the return slot changes hands as follows.

| Point | RSP | Word at RSP |
|---|---|---|
| Opcode entry | `S - 8` | Dispatch marker |
| Binder entry | `S - 8*P - 8` | Unused return slot, contents unspecified |
| Before `call` | `S - 8*P` | Low end of argument area if nonempty |
| Callee entry | `S - 8*P - 8` | Genuine return PC pushed by `call` |
| Before `ret` | `S - 8*P - 8` | Genuine return PC in its original slot |
| After `ret` | `S - 8*P` | First argument if nonempty |
| After caller cleanup | `S` | Caller frame boundary |
| Caller dispatch after resume | `S - 8` | Reinstalled marker |

Reservation subtracts a multiple of 16, preserving the binder's entry
alignment. Binding cannot service safepoints or re-enter Python.
It exits by tail jump, so the stub need not copy the marker. The call stub
discards the unused word before `call`. Future stack-limit failures must restore
the original SP and marker before resuming dispatch or unwinding.

The interpreted callee resets RSP to RBP and pops the caller's RBP.
`ret` consumes the genuine PC exactly where `call` pushed it. A future
x86-64 vector thunk can load register arguments and leave the vector
in place too. Neither path needs to relocate the PC.

```asm
op_return:
    mov     rax, r12
    mov     rsp, rbp
    pop     rbp
    ret

.Lresume_interpreter:
    mov     r12, rax
    mov     r13, rbp
    mov     rdi, [rbp - 16]         // Caller’s tagged CodeObject
    mov     ecx, [rdi + interpreter_below_fp_slots]
    neg     rcx
    lea     rsp, [rbp + rcx*8]      // S
    lea     r11, [rip + interpreter_marker]
    push    r11
    jmp     op_resume_interpreter
```

On [Windows x64](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)
account for native home space, stack arguments and unwind restrictions.
Verify Clang's dispatch convention independently of the platform C ABI.

With [CET shadow stacks](https://docs.kernel.org/arch/x86/shstk.html) active,
a hardware call also creates a protected return record. The synthetic
marker has no shadow entry. Never execute `ret` through it or count it
when discarding protected returns. Restoring only RSP
on a deep exception transfer leaves the next return out of sync. Count the
outstanding machine returns actually discarded, including adapters. Check the
active policy even when CloverVM is embedded.

[Intel's INCSSPQ](https://intel.github.io/SDM/instruction/INCSSPD-INCSSPQ.html)
uses the low eight bits of its operand. A count above 255 requires multiple
adjustments, as in [glibc's longjmp](https://codebrowser.dev/glibc/glibc/sysdeps/x86_64/__longjmp.S.html).

## Implementation boundary

The [migration checklist](single-stack-implementation-plan.md#3-move-execution-and-walking-to-the-native-stack)
covers ordinary and implicit calls, entry and return, collection, exception
transfer and AArch64 side exits. Both ports require a walkable native frame
chain. The separate stack, sentinel and saved frontier are gone.

[AArch64 execution tests](../tests/test_aarch64_execution.cpp) verify
root repair across direct calls and interpreted callbacks. They also
raise through translated direct and indirect calls, check exception
identity and count the raising operation once. A protected call recovers
its handler's local before invoking the callee in the interpreter.
Reconstructing a local handler after a compiled call has begun remains open.

## Evidence and open questions

Small Apple Clang 21 probes with a six-argument `preserve_none` handler,
an ordinary helper call and a `musttail` transfer showed the expected
teardown. Linux x86-64 popped its saved register before `jmp`. Windows
x64 released 40 bytes before `jmp`. An arm64e probe restored FP/LR and
authenticated LR before branching. These were compiler output checks only.

### Comparison with V8

In V8 revision `f60f1d01`, the x64 [Ignition entry trampoline](https://github.com/v8/v8/blob/f60f1d0187d7719d608050e8f43052fdd0828a13/src/builtins/x64/builtins-x64.cc#L1479-L1530)
calls a bytecode handler. Handlers tail-dispatch. The [call bytecode path](https://github.com/v8/v8/blob/f60f1d0187d7719d608050e8f43052fdd0828a13/src/interpreter/interpreter-assembler.cc#L842-L862)
tail-calls argument preparation, which [moves the existing return address](https://github.com/v8/v8/blob/f60f1d0187d7719d608050e8f43052fdd0828a13/src/builtins/x64/builtins-x64.cc#L1630-L1661)
around the outgoing arguments and tail-calls the call builtin. On return
the trampoline decides whether to advance bytecode or leave the frame.
CloverVM's example instead saves an explicit next bytecode PC.

For an interpreted catch, V8 [adjusts the visited-frame count](https://github.com/v8/v8/blob/f60f1d0187d7719d608050e8f43052fdd0828a13/src/execution/isolate.cc#L3369-L3390)
to retain the catching trampoline. The [x64 exceptional path](https://github.com/v8/v8/blob/f60f1d0187d7719d608050e8f43052fdd0828a13/src/builtins/x64/builtins-x64.cc#L5445-L5486)
conditionally adjusts the shadow stack, restores SP and FP and jumps to
the handler entry. [Interpreter re-entry](https://github.com/v8/v8/blob/f60f1d0187d7719d608050e8f43052fdd0828a13/src/builtins/x64/builtins-x64.cc#L1999-L2089)
routes back through the call instruction to establish a valid continuation.
The inspected path does not establish how V8 handles counts above 255.
Its generated handlers also leave CloverVM's C++ handoff question open.

### Decisions still open

- Define synchronization and invalidation for compiled version replacement
  and how a frameless poll slow path preserves its return address and roots.
- Recover the exact instruction PC after failed entry and leave cleanup
  headroom near the [native stack limit](https://github.com/runehol/clovervm/issues/450).
- Verify [protected returns](single-stack-implementation-plan.md#platform-follow-ups)
  on enabled hardware. The x86-64 tests under Rosetta do not cover CET.

### Verification

These cases span the implemented ABI and planned extensions. See the
[implementation plan](single-stack-implementation-plan.md) for completed
checks and outstanding platform coverage.

| Area | Evidence needed |
|---|---|
| Portability | Verify every generated reservation label and binder. Exercise interpreter-only recursion, callbacks and exception transfer on each ABI. |
| Cache | Check size, tracing, hits, misses and invalidation. Change tier under a valid guard and verify the binder reaches the new target. |
| Operand recovery | Check immediate receivers, reflected and unbound operators, retries, descriptors, property getters and method loads. Compare callback counts, argument order and tracing. |
| Argument evaluation | Compare peak temporary counts with #438 and preserve evaluation order. Exercise an unaligned source away from the top of the frame, an empty span and collection during a later argument. Check the ascending destination against the original argument order. |
| Reservation | Cover zero and odd arities, defaults, keywords and expansion. Compare binding and parameter addresses. Check SP after failed validation, stack exhaustion and both return paths. |
| Tiering | Trace calls around budget exhaustion. Verify that the threshold call stays interpreted, the next call enters the published version and a declined compilation leaves the interpreter entry usable. |
| Safepoints | Request collection during binding and verify tier selection is unchanged. Check interpreted entry and resume today. Exercise a pending request during managed recursion at compiled entry. Verify the interpreter resume poll repairs a live tagged result returned by a poll-free leaf. |
| Compiled leaves | Check that boxing and bounded, non-reentrant helpers alone introduce no boundary polls. Verify a straight-line leaf has no polls and a looping leaf services a request on a backedge. Repeat direct calls to a poll-free leaf in a compiled loop and verify the caller services the request. |
| JIT | Inspect both sides of a frameless call. Force a guard exit, collect after recovery and return. Repeat with displaced FPs, spills overlapping the new header and both growing and shrinking frames. |
| Managed entry | Call two closures sharing code through vector entry and eventually indirect entry. Check distinct captures after a side exit at `CopyFreeVars`. Verify a body without free variables ignores unrelated incoming `x20` bits. |
| Code lifetime | Suspend version A, install B and drop external references. Force full collection and verify A's PC still selects A. Resume, load a pool constant and side-exit to the source bytecode. Once A is unreachable, collect again and verify its PC no longer resolves. |
| Direct call lifetime | Keep a compiled caller with a direct call to A alive. Install B and collect with no active A frame or other strong reference to A. Invoke the caller and verify it still reaches A with valid constants and PC metadata. Drop the caller, collect again and verify A can be reclaimed. |
| Exceptional exits | Verify a handler-only input survives a fully clobbering call. Raise before and after assigning a local under one handler. Force collection in a nested call, recover a handler-only value and verify the call runs once. Check explicit raise, cleanup and re-raise across mixed frames. |
| Walking and returns | Exercise recursive native callbacks, an opaque boundary and return after a catch. Test protected return counts around 255, 256 and 510 on enabled hardware. |
| Performance | Compare matched Release runs for short calls, recursion, native helpers, spills, code size and JIT transitions. Measure the cached indirect branch against today's fixed-arity path. |

Keep the regular Debug checks, opcode frame checks and separate Release
forced-reclamation runs. Compare against the [recorded baselines](single-stack-implementation-plan.md#baseline-results).
