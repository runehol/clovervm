# A single stack for the CloverVM interpreter and JIT

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Draft |
| Implementation | Not started |
| Scope | One native stack for Python frames, C++ and any generated code on every supported platform, with AArch64 and x86-64 examples |
| Owning layers | The interpreter owns Python calls and dispatch. Assembly routines own physical stack transitions. The JIT owns compiled frames and recovery. The runtime owns exception search, native entry and root publication. |
| Validated against | `fec916c0` (2026-12-26), current code only |
| Supersedes | N/A |

The proposal puts Python frames on the native stack on every port,
including interpreter-only builds. C++ retains opcode dispatch, argument
binding, exception search and root publication. Each port supplies assembly
for stack transitions. The [current dual-stack convention](function-calling-convention.md)
remains in effect until the proposal is implemented.

**A caller supplies arguments and a machine return address. The callee
owns frame allocation and can allocate nothing.** Optimize for direct
JIT-to-JIT calls using the platform's argument and result registers.
An interpreted caller uses the same return mechanism, with two guaranteed
tail transfers to give assembly control of the stack.

```text
C++ opcode       Resolve the function and select the binding strategy
    musttail →   Reserve outgoing slots in assembly
    branch   →   Bind in C++ and save the caller's bytecode continuation
    musttail →   Call the target entry from the shared assembly stub
        ├─ Interpreted entry adopts the slots and builds the rest of the frame
        └─ JIT entry loads registers and releases the slots for a register call
    return   →   Resume the caller at the shared stub's machine return address
```

The call-site cache chooses **how to bind**. The target code object chooses
**how to execute**. Compiling a function changes the second decision
without changing the first. No binding routine needs an execution-tier
variant.

## Stack ownership at dispatch

An opcode handler may spill, establish a temporary frame and call helpers.
[Clang's `musttail`](https://clang.llvm.org/docs/AttributeReference.html#musttail)
ends the handler's local lifetimes and requires a tail transfer. With the
register-only dispatch ABI proposed here, the next routine must start at
the same stack frontier. A standalone assembly routine can then change SP.

```text
Higher addresses
    Python parameters
    Python frame header                    ← x21, also x29 at dispatch
    Locals, temporaries, continuation slots
    ────────────────────────────────────── ← sp at handler entry
    Optional Clang frame and spills
    ────────────────────────────────────── ← sp while calling a helper
    Native helper frames
Lower addresses
```

Never write below that frontier from a running handler or pass a pointer
into its C++ locals across the transfer. After reservation the new frontier
protects the outgoing arguments from the C++ binder's own spills.
`preserve_none` reduces register saves. Correctness must hold even when a
handler fails the [frameless hot-path check](../tools/check_opcode_frames.py).
Verify register assignments, alignment and stack argument areas per ABI.

## Machine frame record and bytecode state

The [current header](../src/bytecode/code_object.h#L505-L509) has four
words. Keep the last two at predictable offsets in interpreted frames only.
Together these two words are the interpreter's **bytecode state**.

| Slot | Current interpreted entry | Proposed interpreted frame |
|---|---|---|
| `fp[0]` | Previous managed FP | Previous native FP |
| `fp[1]` | Reserved for compiled return, initialized to `not_present` | Incoming machine return address |
| `fp[2]` | Tagged caller code object | This function's tagged code object |
| `fp[3]` | Caller bytecode continuation | This function's suspended bytecode PC |

The interpreter entry stub initializes all four words, including an empty
PC sentinel. An active frame gets its PC from the safepoint context. When
A calls B, A's binder writes the continuation to A's `fp[3]` after binding
succeeds. A overwrites it on the next call. There is no clearing store on
return. The code object remains a tagged root throughout.

A framed compiled function can use just the machine record. A frameless
leaf can omit both words. A side exit must supply any missing state before
publishing an interpreted frame. The examples assume stable bytecode
pointers. If code moves, repair the PC or store an offset and resolve it
against the repaired code object.

## The two tail transfers from an interpreted caller

Both transfers use the [opcode signature](../src/runtime/interpreter.cpp#L72-L102)
and its `preserve_none` calling convention so Clang can enforce `musttail`.
The [AArch64 register assignments](../src/jit/aarch64_jit_entry.S#L9-L24)
stay fixed while their contents change.

| Register | C++ type | Opcode dispatch | First `musttail` to reservation | Second `musttail` to execution |
|---|---|---|---|---|
| `x20` | `Value` | Accumulator | Transient operand or `not_present` | Tagged target function |
| `x21` | `Value *` | Frame pointer | Caller FP | First bound argument or null |
| `x22` | `const uint8_t *` | Bytecode PC | Current instruction PC | Null |
| `x23` | `void *` | Dispatch table | Borrowed resolved `Function *` | Dispatch table |
| `x24` | `CodeObject *` | Active code | Caller code | Null |
| `x25` | `ThreadState *` | Active thread | Active thread | Active thread |

### Resolve and select the reservation entry

Finish iterable expansion, mapping callbacks, string-subclass normalization
and callable resolution before reservation. Reload any values repaired
during re-entry. The function fixes the number of bound parameters,
including defaults and collectors. Keep the actual function because two
closures can share code.

At [cache construction](../src/runtime/interpreter.cpp#L1326-L1361), use
the guarded call shape and receiver-adjusted arity to select a reservation
entry. On a hit the opcode can transfer directly.

```cpp
MUSTTAIL return cache.adaptation_entry(receiver, fp, pc, cache.function,
                                       code_object, thread);
```

Keep the [positional cache](../src/bytecode/code_object.h#L236-L247)'s
function, [guard](../src/runtime/call_target.h#L53-L62), supplied count
and receiver binding. Replace the duplicate code object pointer with
`adaptation_entry`. The entry encodes the adaptation strategy, keeping
the estimated size at 48 bytes. Trace the function and exclude the native
pointer from GC. Rebuild the entry with the plan when the guard fails.
An uncached path can select a generic entry. A dynamic keyword plan must
still validate its inputs.

### A shared list of reservation entries

One architecture-independent `.def` list pairs reservation labels with
C++ binders, following the [bytecode list](../src/bytecode/bytecode.def)
pattern. Illustrative entries include

```cpp
CL_RESERVATION(reserve_exact,            bind_exact)
CL_RESERVATION(reserve_defaults,         bind_defaults)
CL_RESERVATION(reserve_full,             bind_full)
CL_RESERVATION(reserve_keywords,         bind_keywords)
CL_RESERVATION(reserve_expanded,         bind_expanded)
CL_RESERVATION(reserve_binary,           bind_binary)
CL_RESERVATION(reserve_binary_reflected, bind_binary_reflected)
CL_RESERVATION(reserve_descriptor,       bind_descriptor)
CL_RESERVATION(reserve_class_descriptor, bind_class_descriptor)
```

Include the list in C++ to declare the routines with the handler signature.
Each port expands it with one assembly macro that checks space, reserves
slots and branches directly to the named binder, preserving all six inputs.
The branch target is fixed, so no continuation pointer or second dispatch
is needed. Ordinary calls specialize by adaptation. Implicit calls split
only where operand recovery differs. Their binders handle defaults and
collectors in C++.

### Reserve after resolution, before binding

**Every interpreted caller reserves the padded parameter area**, including
exact positional hits. A call `f(1)` to `def f(a, b=2, c=3)` needs three
slots and one padding word on AArch64. Even when counts match, the source
slots can be in the middle of the caller's frame.

The reservation routine obtains the padded count through the resolved
function and lowers SP. The binder finds the first destination at
`code_object->interpreter_frame_low(fp) - 1` using the caller's fixed extent.
This address remains valid while Clang uses the stack below the reservation.
For signed index `i`, write parameter `i` to `first_argument[-i]`. Clear
odd-count padding at the low end to `not_present`. Zero slots leave SP
unchanged and use a null argument pointer.

The [binding paths](function-call-adaptation.md) must guarantee **no Python
re-entry or serviced safepoint from reservation through consumption**.
Build any local plans after reservation. [Expanded binding](../src/runtime/expanded_call.cpp#L149-L249)
can allocate collectors and request collection. Defer service until the
frame is complete. A pending request selects [interpreted entry](../src/runtime/interpreter.cpp#L1164-L1183)
even when compiled code exists. Tiering must respect the same interval.
The collector never scans half-bound slots.

On binding failure or failure to allocate the rest of the callee frame,
restore the original caller SP and propagate at the call instruction.
Preserve that PC through entry failure even if the normal continuation
has already been saved. Discard any outstanding machine return record
consistently with the platform's unwinding rules.

### Recovering implicit call operands

For [ordinary and method calls](../src/runtime/interpreter.cpp#L5975-L6031),
pass the resolved receiver if present. The instruction identifies the
other source slots and any keyword names. A receiver may be an immediate,
so it travels as a tagged value. For the paths below, use the same slot
for the one value that would otherwise disappear with the handler.

| Managed call | Transient value | Recovered by the C++ binder |
|---|---|---|
| Unary operator | Operand | Include it if the selected function takes a receiver |
| Register binary operator | Accumulator operand | Read the other operand from the encoded caller slot |
| Immediate binary operator | Non-immediate operand | Decode the immediate from the instruction |
| Ternary power | Modulus | Read the other two operands from caller slots |
| Descriptor getter on an instance or metaclass path | Selected descriptor | Read the receiver and derive its class |
| Descriptor getter on a class-object path | Selected descriptor | Use `None` and the class receiver |
| Exact property getter | Optional receiver of the resolved getter | Read the object being accessed from the caller slot |

**Operators.** Preserve the [selected operand order and receiver policy](../src/runtime/interpreter.cpp#L2053-L2081).
For a bound `a + b` call, the normal binder supplies `(a, b)` and the
reflected binder supplies `(b, a)`. Omit the receiver for a target that
does not bind one. The selected entry or a valid plan must preserve that
choice even on an uncached path. Never repeat operator lookup to recover it.

The binding continuation and the bytecode continuation serve different
purposes. Before replacing the accumulator, preserve the
[retry index and operand](../src/runtime/interpreter.cpp#L2024-L2051)
where a `NotImplemented` check requires them. On retry, use the
[original instruction and saved operand](../src/runtime/interpreter.cpp#L2822-L2841)
after any re-entry. The accumulator may now contain `NotImplemented`.
Save the correct retry or completion PC when suspending the caller.
Do not assume all operator instructions have retry slots.

**Descriptors.** Replace the [local argument array](../src/runtime/interpreter.cpp#L3084-L3115)
with the selected descriptor in the transient slot. Reconstruct the
[existing getter arguments](../src/object_model/attr.cpp#L770-L792) in
order, either `(descriptor, receiver, type(receiver))` or
`(descriptor, None, receiver)`. Preserve the existing method-load
continuation where required. The [exact property path](../src/runtime/interpreter.cpp#L3061-L3082)
has already resolved the getter and needs its optional receiver instead.
Do not invoke descriptor lookup twice.

Trusted native handlers keep their own paths. The one-transient-value
convention still needs verification for uncached operators, dynamic getters
and internal helpers.

### Bind and hand off the normalized vector

After validation, fill the reserved slots from the source operands,
defaults and collectors. The binder saves the bytecode continuation,
retags the function from `x23` and reconstructs the dispatch table from
the thread's [tracing mode](../src/runtime/interpreter.cpp#L7866-L7869).
The error path needs the correct dispatch table too.

The shared call stub loads the target code object through
[the function](../src/object_model/function.h#L152) and calls its vector
entry. The target signature supplies the logical vector length, which can
differ from the supplied count at the call site. Passing a known length
through the second transfer is an optional optimization.

Interpreter-only ports always use the generic interpreted entry. On JIT
ports a pending poll must override the installed entry and select that
same interpreted path. How to publish and invalidate the entry pointer
remains open.

## One AArch64 call, from dispatch to return

Take an exact fixed-arity cache hit in `caller`, with both functions
interpreted and no pending safepoint.

```python
def add(a, b):
    return a + b

def caller(x, y):
    return add(x, y) * 2
```

### 1. Reserve and bind

After the [guard](../src/runtime/interpreter.cpp#L6118-L6146) succeeds,
`reserve_exact` checks space, subtracts 16 bytes from SP and branches to
`bind_exact`. The binder copies `x` and `y` to the original SP minus 8 and
16 bytes. These are their final slots for interpreted entry. The binder
then saves the continuation and transfers control to the shared stub.

```cpp
fp[3] = encode_frame_payload_ptr(pc + call_instr_len);
MUSTTAIL return interpreter_call(function.raw_value(), first_bound_argument,
                                 nullptr, dispatch, nullptr, thread);
```

### 2. Call the selected entry

The sketches use symbolic offsets for plain Apple arm64. They omit platform
unwind directives and assume the thread register survives the call.

```asm
interpreter_call:
    // Symbolic field loads omit any required pointer tag adjustments.
    ldr     x24, [x20, #function_code_object]
    ldr     x16, [x24, #interpreter_call_entry]
    blr     x16
.Lresume_interpreter:
    adr     x30, interpreter_marker
    ldp     x24, x22, [x29, #16]
    // Decode both payloads and reconstruct dispatch in x23.
    mov     x21, x29
    mov     x20, x0
    b       resume_after_interpreted_call
```

The address after `blr` identifies a suspended interpreter caller. Both
engines return the tagged result in `x0`. The caller resumes with the
result in `x20` and its own repaired bytecode state.

### 3. Adopt the argument area and enter the interpreter

Let `S` be the original caller SP, `P` the padded parameter count and `L`
the padded count below FP, including any continuation pair. On AArch64,
`blr` leaves SP at `S - 8 * P`. The entry thunk subtracts only the four
header words to find the new FP, then reserves `L` slots below it.

```text
entry_sp = S - 8 * P
new_fp   = entry_sp - 32
new_sp   = new_fp - 8 * L
```

This gives the [existing frame layout](../src/bytecode/code_object.h#L606-L642).
For `add`, FP ends up 48 bytes below the original SP.

```text
Higher addresses
    caller's lowest slot
    ─────────────────────────── old sp
    a                           new_fp[5]
    b                           new_fp[4]
    ─────────────────────────── entry sp after binding
    add's suspended PC slot     new_fp[3]
    add's tagged CodeObject     new_fp[2]
    saved incoming x30          new_fp[1]
    previous x29                new_fp[0]  ← new x29
    add's slots below FP
    ─────────────────────────── new sp
Lower addresses
```

```asm
    // x21 points to the first argument. x24 describes add.
    ldr     w11, [x24, #below_fp_slots]
    sub     x12, sp, #32        // Parameters already reserved
    sub     x13, x12, x11, lsl #3
    // Check proposed x13 against the usable stack limit.
    // Prepare x14 = tagged callee CodeObject, x15 = empty PC sentinel.
    mov     sp, x13
    stp     x29, x30, [x12]
    stp     x14, x15, [x12, #16]
    mov     x29, x12
    mov     x21, x12
    // Load the entry bytecode PC into x22 and select Enter via x23 in x16.
    adr     x30, interpreter_marker
    br      x16
```

The two paired stores replace
[`initialize_frame_header`](../src/runtime/interpreter.cpp#L470-L494).
The function remains in the accumulator. [`Enter`](../src/runtime/interpreter.cpp#L3499-L3521)
clears the slots below FP and polls with the parameters and header already
complete. The arithmetic and load handlers continue to tail-call one
another in C++.

### 4. Release the callee and return to the machine continuation

The interpreted `Return` handler is the callee's epilogue. The callee code
in `x24` supplies its above-FP extent. For this example the restored SP is
the caller's original stack frontier. The above-FP extent includes the
adopted arguments and padding, so the caller performs no second adjustment.

```asm
op_return:
    mov     x0, x20
    ldr     w10, [x24, #above_fp_slots]
    add     x11, x29, x10, lsl #3
    ldp     x29, x30, [x29]
    mov     sp, x11
    ret
```

Here `ret` reaches `.Lresume_interpreter` in step 2. The caller reloads
its own bytecode state, keeps the [return safepoint poll](../src/runtime/interpreter.cpp#L7411-L7422)
and dispatches to the multiplication. A compiled caller would instead
receive the result directly in `x0`. **Ordinary Python returns perform no
exception check.**

### If the same call enters compiled code

The vector entry loads the arguments into the compiled ABI registers,
releases the reservation and tail-branches to the compiled body. For
`add`, the last part of the thunk, with the body address in `x16`, is

```asm
    ldp     x1, x0, [sp]     // b at the low address, a above it
    add     sp, sp, #16
    br      x16              // Preserve the caller's LR
```

The compiled body sees the original SP. Direct compiled callers can
bypass the vector thunk. Until a stack argument convention is defined,
calls with more than eight bound parameters stay interpreted.

## JIT frames and side exits

Today the [AArch64 entry thunk](../src/jit/aarch64_jit_entry.S#L146-L159)
saves a native link in a separate 16-byte record, loads arguments from
`x21`-relative slots and calls compiled code. On a normal return it moves the
result from `x0` to `x20` and restores the link. On a
[side exit](../src/jit/aarch64_jit_entry.S#L160-L221) it must dispose of that
native record while keeping the managed activation. The interpreter and JIT
already [overlap their slot storage](jit-register-allocation.md#managed-jit-frame).
A shared machine continuation would let a side exit keep the activation
and its incoming link without a separate native entry record.

### Frameless leaf JIT functions

A guarded `add` that needs no spills, nested calls or published frame
should return in `x0` through the incoming `x30` without touching SP or FP.
This follows the JIT's [demand-driven frame state](aarch64-jit-calling-convention.md#desired-direction-demand-driven-frame-state)
direction. A cold helper path may need to save LR independently.

On guard failure FP still describes the caller. Secure the live inputs
and machine continuation, check space and materialize the missing frame.
There are no frame-relative JIT spills to translate in this case.

### Side exits with different frame pointers

**Express JIT spill slots relative to the destination interpreter FP when
generating the [transition program](jit-transition-program.md).** Both
frame layouts are known at compile time. Translate stack sources before
[ordering parallel moves](../src/jit/transition_program_emitter.cpp#L117-L152).
Interpreter destinations already use that base, so the planner sees
physical overlaps and the [executor](../src/jit/transition_executor.cpp#L42-L75)
still needs only one frame pointer.

```text
delta_bytes = JIT_FP - interpreter_FP
source_slot = (jit_spill_offset_bytes + delta_bytes) / sizeof(Value)
```

For the two-argument AArch64 example, suppose the compiled frame saves
FP and LR at `S - 16` and `S - 8`. Its FP is `S - 16` and the interpreter
FP is `S - 48`. The delta is four slots. A spill at `JIT_FP[-1]` is thus
at `interpreter_FP[3]`, exactly where the bytecode PC will go. Consume
that spill before writing the PC. The move to local `interpreter_FP[-1]`
is a real transfer from slot +3 to slot −1.

At [stack location conversion](../src/jit/aarch64_transition.cpp#L18-L29),
check alignment and signed 16-bit slot range **after** adding the delta
in wide signed arithmetic. [Stack locations](../src/jit/transition_program.h#L40-L58)
already support positive offsets.

At exit, secure the incoming FP and LR before parameter stores can
overwrite them. Check space and keep SP low enough to protect both layouts
through recovery. Pass the destination FP to the executor, defer any
overlapping header writes until their sources are safe, then install the
final interpreter FP, SP and dispatch marker. Which values must stay live
and which can be derived from the compiled PC or return site remains open.

### Addressing JIT spills from SP

Using `x29` as both the native and compiled frame pointer could free
`x21` for allocation. Independently, a fixed SP below the aligned spill
area gives the backend a second addressing base.

The current [AArch64 emitter](../src/jit/aarch64_cfg_emitter.cpp#L77-L109)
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

Use the actual reserved extent including padding and any extra recovery
space. Share the address calculation between the encodability check and
emission, including stack operands consumed directly by instructions such
as `BoxF64`. No runtime addition or extra base register is needed for an
encodable offset. This changes instruction selection independently of the
allocator's frame-size limits.

If a call temporarily lowers SP for outgoing arguments, either account for
that delta at each affected access or keep the outgoing area in the fixed
extent. A native helper's own SP changes disappear when it returns. Test
both sides of the FP and SP limits, including a spill exactly at SP, and
decide how to handle an access outside the reach of both bases.

## Native calls, callbacks and precise collection

Compiled code can call a native helper below its fixed frame using the
platform ABI. Preserve live values across clobbers and LR across nested
calls. A tagged spill needs a root description if the helper can collect.

A native helper can call back into Python while C++ frames are live.

```text
    Python A
    Native helper and C++ roots
    Native entry adapter
    Python B
    Temporary opcode storage
```

The adapter must allocate from the actual native SP after the helper's
frames. [ThreadState](../src/runtime/thread_state.cpp#L229-L273) currently
derives the next free address from the last published managed frame. Using
that address here would overwrite the helper. Keep a real native call into
the adapter so its continuation owns the return to C++.

[`ReturnToNative` and `ReturnExceptionMarkerToNative`](../src/runtime/interpreter.cpp#L7468-L7490)
already distinguish normal and exceptional exits. Under marked dispatch
both must tail-transfer to an epilogue that restores the adapter's genuine
return address before returning to C++. The exception marker
belongs at that boundary. Python exceptions must give the native caller a
chance to run cleanup and propagate pending state before an outer Python
handler is considered.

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

On AArch64, the entry stub above puts the marker in `x30`. On x86-64,
the stub moves the incoming return address into B's header, allocates
B's locals and pushes the marker where a handler expects its return PC.
For a register-only System V dispatch with `r11` available as scratch,
the final transfer looks like this.

```asm
    lea     r11, [rip + interpreter_marker]
    push    r11
    jmp     rax                     // Selected opcode handler
```

A conventional `push rbp` followed by `mov rbp, rsp` now pairs B's FP
with the marker. Ordinary helper calls use real return addresses.
Handler-to-handler `musttail` transfers preserve the synthetic return
address without an extra instruction per opcode.

Establish the marker on first entry and whenever dispatch resumes after
a Python call, JIT side exit or exception transfer. A real call replaces
the live marker. Its machine continuation (such as `.Lresume_interpreter`)
identifies the suspended caller while the callee runs. The marker identifies
the active interpreted frame under C++ dispatch. Its current bytecode PC
and live register roots still come from the safepoint context.

### Walking from a safepoint

Start with native frame walking on paths where we can verify the entire
chain. This avoids pushing a separate managed link into thread state on
every potentially collecting native call. Recursive callbacks naturally
add records to the same chain. The ABI adapter for passing arguments and
returning to C++ can still exist without maintaining a second chain.

1. Start from a known safepoint context with the current PC, frame location
   and live register roots. The top activation has no younger frame to
   describe it. If collection starts in a helper, account for its native
   frames and any temporary C++ handler frame.
2. For each conventional frame record, take the saved FP and machine
   return PC together. They describe the **caller**. For example, if an
   interpreted A calls compiled B, B's saved return PC identifies A's
   resume routine. It says nothing about B's own layout.
3. Classify that caller using the return site and visit its roots as below.
   Repeat to the known outer VM entry boundary. Establish bounds and
   progress before following links. A broken chain is a correctness failure,
   never permission to finish collection with missing roots.

| Caller identified by the return site | How to scan it |
|---|---|
| `interpreter_marker` or known interpreter resume site | Visit and repair the fixed tagged code slot, then use the code object's layout to locate parameters, locals, temporaries and any saved continuation value as in the [current walker](../src/memory/managed_frame_roots.h). Exclude raw PCs and native links. |
| Compiled call site | Look up the machine PC, mark the exact `JitCodeObject` live and visit the writable root locations in that version's reference map. |
| Native code | Follow the native chain without treating arbitrary spills as tagged values. Visit [registered native roots](native-rooting-policies.md) independently. |

Verify that every collecting path exposes the marked boundary or supplies
explicit safepoint metadata, including paths where Clang omits a frame
record. Reload repaired values after re-entry.

### Lifetime of compiled code

**The PC index is weak. Each active compiled frame is a strong root for
the exact `JitCodeObject` it is executing.** Use the current safepoint PC for the top
compiled frame and the saved return PC for each suspended compiled caller.
Mark that version even when the reference map contains no live values.
This requires no dedicated frame slot.

Give each `JitCodeObject` a strong reference to its source `CodeObject`
for interpreter recovery. Extend the [JIT scanner](../src/jit/jit_code_object.h#L56-L65)
to visit that reference alongside the tagged pool constants. The
[`CodeObject` scanner](../src/bytecode/code_object_strong_slots.h#L42-L53)
already retains the installed version. The tracing collector can reclaim
the cycle when it becomes unreachable.

If version B replaces A while A is suspended, new calls can enter B.
A's return PC must still resolve to A for its reference maps, exception
table and transition programs. Keep A's weak index entry until A can be
reclaimed, then invalidate it before freeing the metadata. The
[code cache](jit-code-cache.md) can outlive both versions.

### Where native walking is reliable

On Apple arm64 the platform requires a valid frame chain, allowing omitted
records for cases such as leaf and tail calls. On x86-64 the conventional
pair at `[rbp]` and `[rbp + 8]` has the same shape as the AArch64 pair at
`[x29]` and `[x29 + 8]`. Start by preserving frame pointers in controlled
native code (`-fno-omit-frame-pointer` with Clang) and verifying actual
records across C++, assembly and generated code. A frameless leaf must
make its roots discoverable before reaching any collecting path.

Compiler flags cannot guarantee a walk through prebuilt libraries. A native
call that returns before collection or re-entry need not expose its internal
frames. Before supporting an opaque library that can call back or collect,
verify reliable platform unwinding or introduce a boundary adapter. Such an
adapter could save the suspended managed FP and scan PC, link to the prior
record for recursive entry and restore it on exit. The walker could then
skip the opaque stretch. Keep that fallback local to boundaries that need it.

The shared stack also needs a real overflow policy. Check arithmetic and
available space before committing a frame, account for guard pages and
platform probing, and leave headroom for native calls and exception handling.
A Python recursion limit alone cannot bound C++ stack consumption.

## Exceptions and machine return addresses

Search for the innermost applicable handler or cleanup before discarding
frames. Each frame kind supplies its own lookup key.

| Frame | Raising here | Suspended at a call |
|---|---|---|
| Interpreted | Raising bytecode PC | Saved bytecode continuation minus one byte, as in the [current search](../src/runtime/interpreter.cpp#L620-L653) |
| Compiled | Raising machine PC | Machine return PC recorded for that call |

If D raises through C and B into A, B's saved return address identifies
the call site in compiled A. The unwinder looks up A's exceptional
destination there. It can skip frames without a local handler or cleanup,
but must respect native entry boundaries and C++ cleanup. Assembly
restores the target machine state for the transfer, preserving A's own
incoming link for its eventual return. Ordinary returns need no exception
check.

### Exceptional side exits

**The raising instruction owns the exceptional snapshot.** At compilation
time, use the [bytecode exception table](../src/bytecode/code_object.h#L704-L715)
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

Lower each snapshot to [side-exit arguments](../src/jit/side_exit_lowering.cpp#L153-L191)
on its instruction. This makes handler-only uses visible to allocation
without adding a control-flow edge to a compiled handler. At a call, keep
those inputs recoverable across clobbers and collection. A
[Late use](../src/jit/aarch64_allocation_constraints.cpp#L215-L242)
can force a spill when the call destroys all candidate registers. Any
register used for recovery must be recoverable by the unwinder. Include
live tagged spill slots in the call's reference map.

Initially, each compiled exception-table entry selects a transition
program using the source's allocated locations. Run it to reconstruct
the interpreter frame and enter the handler bytecode with the exception
still pending. The handler performs Python exception matching and cleanup.
Never replay the raising operation. A direct raise can select its known
exit immediately.

### Future compiled landing pads

Keep the snapshot's logical destination independent of how the handler
executes. A [compiled handler entry](../src/jit/core_bytecode_translator.cpp#L24-L31)
could specify the locations and representations of its live parameters.
Generate a landing pad for each source that needs one. Resolve parallel
moves from the snapshot's allocated inputs into those parameters, perform
any required representation conversions and branch to the shared handler.
Keep interpreter recovery available when a conversion cannot be guaranteed.

The same PC lookup could select a machine address for either a transition
thunk or a compiled landing pad. The unwinder would use the same search
in both cases.

### Apple Silicon and other AArch64 targets

Under Apple's [arm64 ABI](https://developer.apple.com/documentation/xcode/writing-arm64-code-for-apple-platforms),
`x29` must address a valid frame record. Check that property throughout
entry, exit and re-entry, including the code visible to asynchronous stack
walkers. Alignment and a plausible pair of words alone are insufficient.

[Pointer authentication](https://clang.llvm.org/docs/PointerAuthentication.html)
on arm64e signs a saved return address with the IB key and entry SP.
Discarding frames needs no separate PAC stack adjustment. The surviving
link must be authenticated with its original signing context. In particular,
saving an incoming link before changing SP and authenticating it with the
callee's lower SP would be wrong. Specify signing points, indirect function
pointer conventions and unwind metadata for assembly and JIT code separately
from the plain arm64 example.

Arm's [Guarded Control Stack](https://docs.kernel.org/arch/arm64/gcs.html)
is a distinct feature. Where enabled, it adds protected return records that
must stay synchronized across nonlocal transfers. Do not infer GCS
enablement from PAC support.

### x86-64

Under the [System V ABI](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/low-level-sys-info.tex),
let `S` be the 16-byte-aligned low end of the caller's managed slots.
The handler enters with the marker at `rsp = S - 8`. For `P` padded
argument slots the reservation stub moves the marker to `S - 8*P - 8`
before jumping to the binder. The first argument can now occupy `S - 8`.
On binding failure restore the marker at `S - 8` before resuming dispatch.

On success discard the binder's marker so `rsp = S - 8*P` before `call`.
The hardware pushes the genuine return PC into the vacated word. An
interpreted callee saves that PC in its header. Its epilogue discards
its own marker, restores the genuine PC at `S - 8` and executes `ret`,
leaving `rsp = S`. A register-only JIT vector thunk must likewise move
the genuine PC to `S - 8` when releasing the arguments before its tail
jump. The interpreter resume stub pushes the marker again after return.
On [Windows x64](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)
account for native home space, stack arguments and unwind restrictions.
Verify Clang's dispatch convention independently of the platform C ABI.

With [CET shadow stacks](https://docs.kernel.org/arch/x86/shstk.html) active,
a hardware call also creates a protected return record. The synthetic
marker has no shadow entry. Never execute `ret` through it or count it
when discarding protected returns. Restoring only RSP
on a deep exception transfer leaves the next return out of sync. Count the
outstanding machine returns actually discarded, including adapters and any
dispatch continuation being recreated. A logical Python frame count alone
can be misleading. Account for the active process or thread policy even
when CloverVM is embedded.

[Intel's INCSSPQ](https://intel.github.io/SDM/instruction/INCSSPD-INCSSPQ.html)
uses the low eight bits of its operand. A count above 255 requires multiple
adjustments, as in [glibc's longjmp](https://codebrowser.dev/glibc/glibc/sysdeps/x86_64/__longjmp.S.html).
Keep this work on the exceptional path. The hardware return predictor and
the protected shadow stack have different purposes. Correctness depends
on the latter wherever it is active.

## What V8 demonstrates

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

## Open questions and verification

Small Apple Clang 21 probes with a six-argument `preserve_none` handler,
an ordinary helper call and a `musttail` transfer showed the expected
teardown. Linux x86-64 popped its saved register before `jmp`. Windows
x64 released 40 bytes before `jmp`. An arm64e probe restored FP/LR and
authenticated LR before branching. These were compiler output checks only.

The first experiment should trace compiled A calling interpreted B.
In B, a spilling opcode handler calls a native helper that calls back into Python.
Force collection in the callback. Verify that the marker selects B's layout
and only A's saved continuation selects A's map. Repeat after a return,
a side exit and a catch. Check SP, FP and both links on each path. The main
unknowns are operand coverage, root discovery inside handlers and the
walkability of each platform's native call paths.

| Area | Evidence needed |
|---|---|
| Portability | Verify every generated reservation label and binder. Exercise interpreter-only recursion, callbacks and exception transfer on each ABI. |
| Cache | Check size, tracing, hits, misses and invalidation. Change tier under a valid guard and verify the binder reaches the new target. |
| Operand recovery | Check immediate receivers, reflected and unbound operators, retries, descriptors, property getters and method loads. Compare callback counts, argument order and tracing. |
| Reservation | Cover zero and odd arities, defaults, keywords and expansion. Compare binding and parameter addresses. Check SP after failed binding, stack exhaustion and both return paths. Force a collection request during binding. |
| JIT | Inspect both sides of a frameless call. Force a guard exit, collect after recovery and return. Repeat with displaced FPs, spills overlapping the new header and both growing and shrinking frames. |
| Code lifetime | Suspend version A, install B and drop external references. Force full collection and verify A's PC still selects A. Resume, load a pool constant and side-exit to the source bytecode. Once A is unreachable, collect again and verify its PC no longer resolves. |
| Exceptional exits | Raise before and after assigning a local under one handler. Force collection in a nested call, recover a handler-only value and verify the call runs once. Check explicit raise, cleanup and re-raise across mixed frames. |
| Walking and returns | Exercise recursive native callbacks, an opaque boundary and return after a catch. Test protected return counts around 255, 256 and 510 on enabled hardware. |
| Performance | Compare matched Release runs for short calls, recursion, native helpers, spills, code size and JIT transitions. Measure the cached indirect branch against today's fixed-arity path. |

Keep the regular Debug checks, opcode frame checks and separate Release
forced-reclamation runs. There are no unified-stack performance results yet.

### Optional fused reservation and binding

Prioritize direct JIT-to-JIT calls on hot paths. If interpreter measurements
justify specialization, an exact two-argument entry could check space,
load the source pair and reserve and fill both slots with one pre-indexed
store. It must still save the caller's bytecode continuation and follow
the same failure and root rules. The baseline uses the C++ binder.
