# A single stack for the CloverVM interpreter and JIT

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Draft |
| Implementation | The new frame layout runs on the managed stack in [#357](https://github.com/runehol/clovervm/pull/357). Incremental positional and explicit keyword allocation landed in [#437](https://github.com/runehol/clovervm/pull/437) and [#438](https://github.com/runehol/clovervm/pull/438). |
| Scope | One native stack for Python frames, C++ and any generated code on every supported platform, with AArch64 and x86-64 examples |
| Owning layers | The interpreter owns Python calls and dispatch. Assembly routines own physical stack transitions. The JIT owns compiled frames and recovery. The runtime owns exception search, native entry and root publication. |
| Validated against | [`main` at `7ed0c540`](https://github.com/runehol/clovervm/commit/7ed0c5400b6af1f55ead562030c73b86fcecf644) (2026-12-31). Assembly sketches and the proposed ABI remain unimplemented. |
| Supersedes | N/A |

Use the native stack for Python, C++ and compiled frames on every port,
including interpreter-only builds. The [dual-stack convention](function-calling-convention.md)
remains in effect today.

**The callee owns its frame. The caller owns argument cleanup on both
AArch64 and x86-64.** The callee restores the caller FP and returns through
the machine return address. The caller restores its own stack extent before
resuming execution. A direct JIT-to-JIT call can pass arguments in
registers and a leaf can return without allocating a frame. An interpreted
caller reaches the same machine call through two `musttail` transfers.

```text
C++ opcode       Resolve the function and select the binding strategy
    musttail →   Reserve outgoing slots in assembly
    branch   →   Bind supplied arguments and defaults in C++
    musttail →   Call the target entry from the shared assembly stub
        ├─ Interpreted entry adopts the slots and builds the rest of the frame
        └─ JIT entry loads registers and releases the slots for a register call
    return   →   Restore the caller's SP and resume at its bytecode continuation
```

| Decision | Owner | Result |
|---|---|---|
| How to bind arguments | Call-site cache | Reservation routine paired with a C++ binder |
| Which code to enter | Target code object | Interpreter entry or a compiled version's vector entry |
| How to resume the caller | Machine return address | Interpreter resume stub or compiled continuation |
| How to restore SP | Caller continuation | Use the caller's frame extent, independent of callee arity |

The [worked call](#one-aarch64-call-from-dispatch-to-return) follows both
execution paths. The [call convention](#interpreter-call-convention)
specifies the register assignments. The same machine records support
[stack walking](#stack-walking-and-collection) and
[exception unwinding](#exception-unwinding). The [migration order](#proposed-migration-order)
groups the changes that must agree on the frame layout.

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
| `fp[2]` and up | Parameter 0, parameter 1, …, then any padding | No stack arguments for register-only entry |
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
register-only dispatch ABI proposed here, the next routine must start at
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

Suppose compiled A calls interpreted B. B saves A's return PC in its
machine frame record. If B just branches into C++ with that same return
PC, a spilling opcode handler can save **B's FP paired with A's PC**.
The walker would apply A's compiled reference map to B's interpreted slots.

Give the handler a distinct synthetic return address, `interpreter_marker`,
after saving B's genuine link. Use a unique executable label that traps
if reached. The walker sees two unambiguous records.

| Frame record | Saved FP | Saved return address | Frame to scan |
|---|---|---|---|
| C++ opcode handler | B's FP | `interpreter_marker` | Interpreted B |
| Interpreted B | A's FP | Compiled continuation in A | Compiled A |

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
cached entry is `reserve_fixed` and `receiver` is `not_present`.

```cpp
MUSTTAIL return cache.adaptation_entry(
    receiver, fp, pc, cache.function, std::bit_cast<CodeObject *>(&cache),
    thread);
```

The stub loads the padded byte count from the function, checks space, subtracts
16 bytes from SP and branches to `op_adapt_fixed`. The binder reads `x` then
`y` from descending temporaries and writes them in ascending order
starting at the low end of the reservation. It saves the caller's next bytecode PC and makes the second
transfer.

```cpp
fp[-1] = encode_frame_payload_ptr(pc + call_instr_len);
MUSTTAIL return interpreter_call(function.raw_value(), first_bound_argument,
                                 nullptr, dispatch, nullptr, thread);
```

### 2. Call the selected entry

The shared stub loads the code object through [the function](../src/object_model/function.h#L152)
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
`Enter`. The [C++ endpoint](../src/runtime/interpreter.cpp#L3379) loads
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

**Every AArch64 managed function call passes the tagged target `Function`
in `x20`**, including direct compiled calls and functions without free
variables. The vector entry preserves it. Bound arguments still start
in `x0`. This replaces the [direct-call convention on main](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/doc/jit-reference-maps.md#L341-L351)
where only closures take an input in `x20` and receive the closure tuple.

The callee loads the closure from the actual function instance when
needed. If a side exit resumes at `CopyFreeVars`, recover that function
as the interpreter accumulator. Track it as a tagged root while live.
Specializing the closure convention can wait.

The vector entry loads up to eight arguments into `x0` through `x7`,
releases the reservation and tail-branches to the compiled body. For
`add`, the thunk finishes with the body address in `x16`.

```asm
    ldp     x0, x1, [sp]     // a, b in parameter order
    add     sp, sp, #16
    br      x16              // Preserve the caller's LR
```

The AArch64 register entry can release the vector early because all
arguments now live in registers. The compiled body sees the original SP.
The same caller continuation restores SP from FP whether the vector is
still present or already gone. Adding the argument size to the incoming
SP would release the same space twice.

Direct compiled callers can bypass the vector thunk. Keep the [current eight-parameter entry limit](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/doc/aarch64-jit-calling-convention.md#L14-L22)
until the vector thunk and compiled callee agree on stack arguments.

Both paths reach the same compiled body. If the JIT specializes `add`
to a straight-line, non-allocating leaf, it can omit all polls.
With guards satisfied, it returns in `x0` through the incoming `x30`
without touching SP or FP, even with a request pending. For entries
that retain a poll, the slow path must protect the incoming link and
expose live roots before collection, consistent with
[demand-driven frame state](aarch64-jit-calling-convention.md#desired-direction-demand-driven-frame-state).

## Interpreter call convention

Both transfers use the [opcode signature](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L73-L103)
and its `preserve_none` calling convention so Clang can enforce `musttail`.
The [AArch64 register assignments](../src/jit/aarch64_jit_entry.S#L9-L24)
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
3. On success, retain the compiled version through `CodeObject::jit_code`
   before publishing its compatible vector entry in `interpreter_call_entry`.
   The executable address alone does not keep the version alive. If compilation
   is declined, leave the interpreter entry installed and the budget exhausted.
4. Poll for a pending safepoint, then continue with the next bytecode.
   The current frame never transfers into the newly compiled body.

On the managed stack, `op_invoke_function` still looks up the published
`JitCodeObject` and selects its existing entry thunk. The native call stub
will replace that lookup with the executable pointer load. The native
entry adapter runs directly through the interpreter and has a zero budget.

With a budget of 100, the compiler sees feedback from calls 1–99. Call 100
publishes the entry before running its body. The next call through the
pointer can use it immediately, including a recursive call from that body.
Explicit publication also takes effect on the next call. Interpreter-only
builds use the same entry stub and omit the tiering check.

### Caller temporaries on main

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

### Proposed outgoing parameters

Keep these source conventions. The [interpreter at the merge commit](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L1256-L1272)
still copies positional arguments downwards into a separate managed frame.
The single-stack migration changes the destination. Reserve aligned native
stack space once the function is known, bind into ascending slots and let
the interpreted callee adopt them or the JIT entry load and release them.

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
Clang's spills. Reservation writes no slots. For odd arities the alignment
word at `args[N]` has unspecified contents. Exclude it from binding,
snapshots and root scans. A paired AArch64 load may read that word into
an unused argument register.

For zero parameters, reservation returns `caller_low` unchanged and writes
nothing. The empty vector still identifies where to build the frame.
On the native stack, a zero-slot reservation leaves SP unchanged.

On the managed stack, `link_managed_caller` saves the caller's bytecode
continuation and writes the previous FP directly below the vector at
`args - FrameAboveFpSlots`. Ordinary binders do this after binding.
Implicit calls do it before repurposing the caller FP register.

The second `musttail` passes the tagged function, argument vector, null PC,
active dispatch table, null code object and thread to `op_invoke_function`.
The handler derives the new FP from the vector for every arity, initializes
the remaining frame header and selects interpreted or compiled entry. The
previous FP stays in the frame until return or unwind.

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
Validate local expanded plans before reservation.
[Expanded binding](../src/runtime/expanded_call.cpp#L149-L249)
can request collection while allocating the `*args` tuple or `**kwargs`
dictionary. Compilation can also leave a request pending.

**Both tiers poll at the end of `Enter` by default.** Keep
[tier selection](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L1148-L1162)
independent of pending requests. The call instruction, reservation stub,
binder and transfer stubs do not poll.

The interpreter polls after slot initialization and any compilation. The
[current JIT translator](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/core_bytecode_translator.cpp#L197-L202)
already models initial slot values and emits no code for `Enter`. Add a
poll there even when initialization needs no machine instructions.

The JIT may omit **both entry and return polls** when it proves the
compiled function is a **non-allocating leaf**. The function cannot
recurse or increase allocation pressure. A straight-line leaf needs no
polls. A leaf with loops polls only on loop backedges, covering every
cycle even if the function never returns.

A request raised during binding stays pending until the next poll.
An interpreted caller still polls in its own resume continuation with
its frame restored and the result in the accumulator. A direct compiled
caller can continue without polling at the call site. Its own recursion
and loop polls ensure repeated leaf calls cannot defer collection
indefinitely.

After validation, fill the reserved slots from the source operands,
defaults, `*args` and `**kwargs`. Both binder paths tag the resolved
function and reload the active dispatch table pointer
from [ThreadState](../src/runtime/thread_state.h). Switching tracing selects
the table once. The error path also needs the active table.

The target signature gives the logical argument count. Passing a known
count explicitly is optional. Interpreter-only ports always use the
generic interpreted entry.

On reservation failure, restore the caller's original SP and propagate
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
The original PC and FP stay available on failure. Once native reservation
is active, the catch stub restores SP even if validation fails before any
argument slots are written.

The interpreter declares both sides with C linkage and the six-argument
handler convention. Managed-stack caches still point directly at the C++
binders. CMake selects the [AArch64](../src/runtime/aarch64_interpreter.S)
or [x86-64](../src/runtime/x86_64_interpreter.S) implementation for both
the VM and the ABI probe. Each file defines two macros, `reserve` and
`reserve_implicit`, that branch directly to the named binder.
The target compiler supplies the byte-count field offset. Stack-limit
handling and failure recovery are still required before enabling dispatch.
Ordinary reservation stubs preserve all six inputs. Their cache entries
will point at the reservation labels. Each implicit stub replaces the PC
with the destination pointer on success.

A fixed branch target removes a second dispatch. One binder serves both
execution tiers. If measurements warrant it, an exact two-argument stub
could fuse reservation and binding with a pre-indexed pair store. It must
still reserve the slots, save the continuation and respect the same failure
and rooting rules.

### Prepared calls

`CallPrepared function_constant, first_arg, count` invokes a known function
with one value per parameter. Class bodies receive their hidden name and
bases this way. Generated thunks can forward a receiver, defaults and packed
`*args` and `**kwargs` without adapting them a second time.

The opcode selects the fixed positional binder directly. It passes the
function in `x23`, a null cache in `x24` and no implicit receiver. The binder
decodes the source range and instruction length from the PC, copies descending
temporaries into ascending parameters and uses ordinary tier selection.
On the native stack this path will use the same fixed reservation stub as
a positional cache hit.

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

On the managed stack, `prepare_implicit_call` reserves the vector and
links the caller before reusing the FP argument for operand bits. The
opcode tail-calls the selected `op_bind_implicit_*` with the vector in
`x22`. Each binder tail-calls `op_invoke_function` for tier selection.
On the native stack the opcode will target the matching
`reserve_implicit_*` stub first.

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

**Descriptors.** Construct the [getter arguments](../src/object_model/attr.cpp#L770-L792)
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

The [current JIT thunk](../src/jit/aarch64_jit_entry.S#L146-L221) keeps
a separate native link while the interpreter and JIT
[share managed slots](jit-register-allocation.md#managed-jit-frame).
A single stack lets a side exit retain the incoming machine continuation.
For a frameless leaf, FP still describes the caller. Secure the live
registers and link before building the interpreter frame.

[FrameLayout](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/frame_layout.cpp#L19-L70) already projects
incoming arguments, spills and outgoing arguments into FP-relative
offsets. Adapt its header size and projections to the new machine record.
The [AArch64 allocator](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/aarch64_allocation_constraints.cpp#L250-L284)
already assigns excess managed arguments to stack slots. Executing a
direct managed call still requires backend support.

A compiled caller knows its own frame extent at code generation time.
Its continuation can restore SP relative to the restored FP without a
metadata load. Omit that adjustment only when every possible return path
already leaves SP at the expected address. A register-only call can still
side-exit into an interpreted frame whose parameters remain on the stack
when it returns. The same continuation must handle both outcomes.

### Side exits with different frame pointers

**Express JIT spill slots relative to the destination interpreter FP when
generating the [transition program](jit-transition-program.md).** Both
frame layouts are known at compile time. Translate stack sources before
[ordering parallel moves](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/transition_program_emitter.cpp#L121-L156).
Interpreter destinations already use that base, so the planner sees
physical overlaps and the [executor](../src/jit/transition_executor.cpp#L42-L75)
still needs only one frame pointer.

```text
delta_bytes = JIT_FP - interpreter_FP
source_slot = (jit_spill_offset_bytes + delta_bytes) / sizeof(Value)
```

For the two-argument AArch64 example, suppose the compiled frame saves
FP and LR at `S - 16` and `S - 8`. Its FP is `S - 16` and the interpreter
FP is `S - 32`. The delta is two slots. A spill at `JIT_FP[-1]` now
overlaps `interpreter_FP[1]`, the incoming return address. Move the
spill to its destination (for example, local `interpreter_FP[-5]`)
before installing that link. With this JIT prologue the delta is exactly
the padded parameter size, so zero-argument calls share an FP.

At [stack location conversion](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/aarch64_transition.cpp#L18-L29),
check alignment and signed 16-bit slot range **after** adding the delta
in wide signed arithmetic. [Stack locations](../src/jit/transition_program.h#L40-L58)
already support positive offsets.

At exit, secure the incoming FP and LR before parameter stores can
overwrite them. Keep SP low enough to protect both layouts
through recovery. Pass the destination FP to the executor, defer any
overlapping header writes until their sources are safe, then install the
final interpreter FP, SP and dispatch marker. Which values must stay live
and which can be derived from the compiled PC or return site remains open.

### Addressing JIT spills from SP

Using `x29` as both the native and compiled frame pointer could free
`x21` for allocation. Independently, a fixed SP below the aligned spill
area gives the backend a second addressing base.

The current [AArch64 emitter](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/aarch64_cfg_emitter.cpp#L132-L162)
checks direct stack accesses against the managed FP. The
[address encoder](../src/jit/aarch64_assembler.cpp#L94-L117) has two useful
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
destruction, including exceptional returns. C++ selects the outermost
stub at depth one and the recursive stub at greater depths. The scope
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
| Compiled call site | Look up the machine PC, mark the exact `JitCodeObject` live and visit the writable root locations in that version's reference map. |
| Native code | Follow the native chain without treating arbitrary spills as tagged values. Visit [registered native roots](native-rooting-policies.md) independently. |

Verify that every collecting path exposes the marked boundary or supplies
explicit safepoint metadata, including paths where Clang omits a frame
record. Reload repaired values after re-entry.

### Lifetime of compiled code

On `main`, each [`JitCodeObject`](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/jit_code_object.h#L23-L41)
already owns a frame layout and a [return-PC reference map table](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/reference_map_table.h#L13-L27).
That table answers which roots to visit within a known version. The
[AArch64 emitter](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/aarch64_cfg_emitter.cpp#L1174-L1193)
still rejects instructions requiring a reference map.

The proposed **weak PC index** identifies the version that owns the PC.
**Each active compiled frame roots that exact
`JitCodeObject`.** Use the current safepoint PC for the top
compiled frame and the saved return PC for each suspended compiled caller.
Mark that version even when the reference map contains no live values.
This requires no dedicated frame slot.

Give each `JitCodeObject` a strong reference to its source `CodeObject`
for interpreter recovery. Extend the [JIT scanner](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/jit_code_object.h#L59-L68)
to visit that reference alongside the tagged pool constants. The
[`CodeObject` scanner](../src/bytecode/code_object_strong_slots.h#L42-L53)
already retains the installed version. The tracing collector can reclaim
the cycle when it becomes unreachable.

**Each compiled caller strongly references the exact `JitCodeObject`
targeted by each direct call.** Trace these references alongside the
caller's other strong slots. If B replaces A, calls through the updated
entry can reach B. An existing direct call to A keeps A alive even when
no frame is executing it. Replacing the entry leaves that call targeting A.

If A is suspended during replacement, its frame independently roots A.
A's return PC must still resolve to A for its reference maps, exception
table and transition programs. Keep A's weak index entry until A can be
reclaimed, then invalidate it before freeing the metadata. The
[code cache](jit-code-cache.md) can outlive both versions.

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

For prebuilt libraries that can collect or call back, verify platform
unwinding or use a boundary adapter. The adapter can save the suspended
managed FP and scan PC, link to the previous record for recursive entry
and restore it on exit. The walker can then skip the opaque frames.

## Exception unwinding

Search for the innermost applicable handler or cleanup before discarding
frames. Each frame kind supplies its own lookup key.

| Frame | Raising here | Suspended at a call |
|---|---|---|
| Interpreted | Raising bytecode PC | Saved bytecode continuation minus one byte, as in the [current search](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L598-L629) |
| Compiled | Raising machine PC | Machine return PC recorded for that call |

If B raises into compiled A, the return PC into A identifies both the
executing version and its exceptional destination. Skip frames without a handler
or cleanup, respecting native boundaries. Restore the target state and
preserve A's incoming link for its eventual return.

### Interpreted catch transfer

`propagate_pending_exception` counts one discarded call each time the search
moves to an interpreted caller. A handler in the raising frame has count
zero. The catching frame keeps its incoming return address. The native
entry adapter catches an escaping exception before the search reaches C++.

The tail transfer uses the opcode convention. The accumulator register
(`x20` or `r12`) carries the raw count. The other arguments are the target
FP, handler bytecode PC, dispatch table, target code object and thread.
The handler PC takes precedence over the frame's saved normal continuation.

On the managed stack the transfer goes directly to `op_dispatch_catch`.
On the native stack `cl_interpreter_catch` first adjusts the x86-64 shadow
stack if active, installs the target FP and shares SP and marker restoration
with normal resume. It jumps to `op_dispatch_catch`, which replaces the
raw count with `None` before dispatch so the accumulator holds a valid tagged
value. Handler bytecode cannot rely on the incoming accumulator. The
exception stays in `ThreadState`.

### Exceptional side exits

**The raising instruction owns the exceptional snapshot.** At compilation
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

The single-stack migration can proceed without compiling calls that
need local exceptional recovery. Until the JIT supports such a site,
side-exit **before** the call and let the interpreter execute it once.

When adding that support, decide how a call instruction separates its
variable-length [call arguments](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/instruction.def#L462-L496)
from its recovery operands. Today [side-exit arguments](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/instruction.cpp#L109-L116)
start immediately after the fixed operands, where the call arguments
also begin. In `g(a)` with a handler that reads `x`, the allocator must
treat `a` as an Early argument and `x` as a Late recovery use without
counting `x` toward the call's arity.

### Future compiled landing pads

Later the same lookup could select either a transition thunk or a
generated landing pad. Give the [compiled handler](../src/jit/core_bytecode_translator.cpp#L24-L31)
an entry contract for its live parameters. Each pad resolves parallel
moves and conversions from one source's allocated snapshot into that
contract, then branches to the shared handler. Retain interpreter recovery
when conversions cannot be guaranteed.

## Platform requirements

**Do not check for interpreter recovery space at each compiled entry.**
Allocate only the compiled frame. If a side exit or exception requires a
larger interpreter frame, grow the native stack as needed during recovery.

Handle exhaustion under the VM's general stack-overflow policy. Account
for platform stack limits, guard pages and required stack probing. A
Python recursion limit can bound call depth, but frame sizes vary. How
to preserve enough space for cleanup near the native limit remains open.
When obtaining platform stack limits, revisit using the upper bound to
reject out-of-range frame records before reading them.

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
alignment. Binding cannot service safepoints, re-enter Python or unwind.
It exits by tail jump, so the stub need not copy the marker. The call stub
discards the unused word before `call`. On reservation failure restore the
original SP and marker before resuming dispatch or unwinding.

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

## Proposed migration order

Track the work and verification for each stage in the
[single-stack implementation plan](single-stack-implementation-plan.md).

1. **Prepare independently.** Keep the caller temporaries from #437 and #438.
   Test the reservation and binder pairs, frame projections, recovery moves and
   version lookup in isolation. Probe each port's handler prologues and
   tail transfers before relying on them for collection.
2. **Migrate the frame layout together.** Change the producers and
   consumers listed below as a unit. The new slot order and binding
   direction can be exercised on the managed stack before moving Python
   frames to the native stack. Update call, return and exception search
   together when bytecode state changes ownership.
3. **Switch interpreter calls and walking together.** For each port, pair
   stack reservation, entry and return with marker installation, stack
   limits, native callbacks, root discovery and exception transfer.
   Delete the separate managed stack allocation and its published
   frontier from [ThreadState](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/thread_state.cpp#L234-L278).
   Remove `clover_frame_frontier`, `link_native_entry_frame` and
   `restore_native_caller` along with their callers' bookkeeping.
   Let a direct native [`poll_safepoint()`](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/thread_state.h#L254-L263)
   [publish the polling thread's walk](#publishing-a-suspended-stack) before
   collection without requiring a Python callback. Follow the native
   chain to the managed caller and visit registered native roots separately.
   Keep the [native poll regression test](https://github.com/runehol/clovervm/blob/7ed0c5400b6af1f55ead562030c73b86fcecf644/tests/test_interpreter.cpp#L9035-L9064).
   Replace its sentinel check with a walk to the outer VM entry and verify
   that collection repairs both the helper's root and the caller's alias.
   Switch JIT entry and side-exit thunks with the interpreter on JIT ports.
   Keep compiled code free of managed calls and safepoints at this stage.
   Defer the compiled `Enter`, return and loop polls described above.
   A pending request leaves tier selection unchanged. Service it on
   interpreter re-entry after return or side exit, once the compiled
   activation is gone. This lets the stack migration proceed before the
   collector can scan compiled frames.
   Verify interpreter-only builds on the same stack convention.
4. **Enable compiled safepoints and direct compiled calls together.**
   Require working reference maps and active-version rooting before any
   path can service a safepoint with a compiled activation on the stack.
   Trace direct call targets from each compiled caller. Apply the leaf
   poll rules and require exceptional recovery for supported
   call sites. Keep unsupported calls on the interpreter path. Compiled
   landing pads and fused binders can follow independently.

### Frame layout dependencies

The [frame layout](../src/bytecode/code_object.h#L505-L530) separates the
two-word machine record from the four interpreter-only slots. Above FP count the record and padded
arguments. Below FP include both fixed pairs in the extent. Only the
continuation pair participates in the `Enter` clear.

- Remove the [logical register conversions](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/bytecode/code_object.h#L658-L683)
  from the builder, decoder, disassembler and JIT. Use [signed register
  numbers](#bytecode-registers-are-frame-offsets) throughout. Assert in the
  builder that every nonempty explicit range lies entirely within allocated
  temporaries. Enumerate its elements with `first - i` in bytecode effects.
  Short loads and stores use the same offsets as their explicit forms.
- Test the [width selector](https://github.com/runehol/clovervm/blob/7ed0c5400b6af1f55ead562030c73b86fcecf644/src/bytecode/code_object_builder.cpp#L1467-L1503)
  at both signed byte boundaries. The default width reaches 126 parameters
  and 124 locals or temporaries. Larger offsets use wide operands.
  Preserve the width and prefix PC when recovering an operator for retry.
- Update [free-variable initialization](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L3518-L3535),
  [native handle cells](../src/api/extension_handle.h#L103-L115) and the
  [root walker](../src/memory/managed_frame_roots.h) together. Starting a
  local range immediately below FP would overwrite or scan bytecode state.
- Update [JIT frame-state ordering](../src/jit/bytecode_state.h) and
  [entry constraints](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/aarch64_allocation_constraints.cpp#L56-L101)
  so recovery destinations and physical entry locations agree with the
  new layout. Compiled entry must remain free to omit interpreter slots.
- Adjust the [transition executor's padding clear](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/jit/transition_executor.cpp#L145-L152).
  End the half-open range at `fp - 4 - n_locals - n_temporaries`. Restore
  live continuation state separately or initialize both slots to
  `not_present` before publishing the recovered frame. Verify that a
  single recovered local at `fp[-5]` survives the clear and collection.
- Remove conditional continuation allocation and `has_continuation_slots()`.
  Keep the 16-bit `Enter` operand `L` independent of both fixed pairs.
  Compute the clear count as `uint32_t(L) + 2` and the below-FP extent
  as `uint32_t(L) + 4`. Test `L = 0` and `L = 65,534`. The latter clears
  65,536 slots and reserves 65,538 below FP.
- Cache zero-based argument indices for explicit and expanded keywords.
  Reserve `UnmatchedKeyword` (`-1`) for keywords destined for `**kwargs`.
  For `def f(a, **kw)`,
  verify a cache hit on `f(a=1, x=2)` binds `a` at index zero and collects
  only `x` in `kw`.
- Handle a separate implicit receiver even on exact positional hits.
  Write it to `args[0]` and copy only explicit arguments with
  `args[1 + i] = src[-i]`. Test a descriptor returning a callable instance
  `c` for `holder.m()`. The binder must supply `c` as `self` without
  reading an empty argument range.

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

### First integration experiment

Start with interpreted A calling interpreted B. In B, a spilling opcode
handler calls a native helper that calls back into Python. Force collection
in the callback and check SP, FP and both saved links. Once compiled
calls are available, repeat with compiled A. Verify that the marker selects
B's layout and only the return PC into A selects A's reference map.
Repeat after a return, a side exit and a catch.

### Decisions still open

- Specify synchronization and invalidation when replacing a published
  version. Define how a frameless compiled entry exposes register
  roots and preserves its return address on the poll's slow path.
- Settle exact PC recovery after entry failure.
- Account for [class bodies](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L5778-L5816)
  entered without a function, [caller introspection](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L7082-L7121)
  with the new header, and [tracing](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/runtime/interpreter.cpp#L7500-L7538)
  after the callee's frame has been released.
- Specify how [extension initialization](https://github.com/runehol/clovervm/blob/5e7fd917d4c669e0d4c877c5a8d5b5ff9132acd4/src/import_system/native_extension_loader.cpp#L168-L189)
  exposes its handle cells during collection.

### Verification

| Area | Evidence needed |
|---|---|
| Portability | Verify every generated reservation label and binder. Exercise interpreter-only recursion, callbacks and exception transfer on each ABI. |
| Cache | Check size, tracing, hits, misses and invalidation. Change tier under a valid guard and verify the binder reaches the new target. |
| Operand recovery | Check immediate receivers, reflected and unbound operators, retries, descriptors, property getters and method loads. Compare callback counts, argument order and tracing. |
| Argument evaluation | Compare peak temporary counts with #438 and preserve evaluation order. Exercise an unaligned source away from the top of the frame, an empty span and collection during a later argument. Check the ascending destination against the original argument order. |
| Reservation | Cover zero and odd arities, defaults, keywords and expansion. Compare binding and parameter addresses. Check SP after failed validation, stack exhaustion and both return paths. |
| Tiering | Trace calls around budget exhaustion. Verify that the threshold call stays interpreted, the next call enters the published version and a declined compilation leaves the interpreter entry usable. |
| Safepoints | Request collection during binding and verify tier selection is unchanged. Check that interpreted and non-leaf compiled entries service it before the body runs. Verify the interpreter resume poll repairs a live tagged result returned by a poll-free leaf. |
| Compiled leaves | Inspect non-allocating leaves for absence of entry and return polls. Verify a straight-line leaf has no polls and a looping leaf services a request on a backedge. Repeat direct calls to a poll-free leaf in a compiled loop and verify the caller services the request. |
| JIT | Inspect both sides of a frameless call. Force a guard exit, collect after recovery and return. Repeat with displaced FPs, spills overlapping the new header and both growing and shrinking frames. |
| Managed entry | Call two closures sharing code but capturing different values through both vector and direct entry. Force a side exit at `CopyFreeVars` and check each result. Verify ordinary direct calls also supply the function in `x20`. |
| Code lifetime | Suspend version A, install B and drop external references. Force full collection and verify A's PC still selects A. Resume, load a pool constant and side-exit to the source bytecode. Once A is unreachable, collect again and verify its PC no longer resolves. |
| Direct call lifetime | Keep a compiled caller with a direct call to A alive. Install B and collect with no active A frame or other strong reference to A. Invoke the caller and verify it still reaches A with valid constants and PC metadata. Drop the caller, collect again and verify A can be reclaimed. |
| Exceptional exits | Verify a handler-only input survives a fully clobbering call. Raise before and after assigning a local under one handler. Force collection in a nested call, recover a handler-only value and verify the call runs once. Check explicit raise, cleanup and re-raise across mixed frames. |
| Walking and returns | Exercise recursive native callbacks, an opaque boundary and return after a catch. Test protected return counts around 255, 256 and 510 on enabled hardware. |
| Performance | Compare matched Release runs for short calls, recursion, native helpers, spills, code size and JIT transitions. Measure the cached indirect branch against today's fixed-arity path. |

Keep the regular Debug checks, opcode frame checks and separate Release
forced-reclamation runs. There are no unified-stack performance results yet.
