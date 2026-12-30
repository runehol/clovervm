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

Can we put Python frames on the native stack and keep writing the interpreter
in C++? The promising observation is that **we only need control of the stack
pointer at frame transitions**. An opcode handler can spill registers, create
a native frame and call C++ helpers. If it ends in a guaranteed tail call to a
small assembly routine, its temporary frame is gone when that routine starts.
The routine can then reserve or release a Python frame and hand control back
to C++.

The [current calling convention](function-calling-convention.md) deliberately
prepared for a single stack. Frames grow down, have 16-byte alignment and own
their parameters. The first two header words have room for a previous frame
pointer and a machine return address. The question left open by that layout
was how to let Clang and the VM take turns managing the same stack.

Today the AArch64 JIT keeps the managed frame in `x21` while `sp` and `x29`
serve the platform ABI. If compiled code can use `x29` for both purposes, the
allocator could gain one general-purpose register. The interpreter can keep
passing its own frame pointer in `x21` even then. Placing `sp` at the low end
of the frame in both engines also lets generated code reach deep spills
with positive offsets, a concrete benefit even if we keep `x21`.
The performance impact depends on transition costs, argument binding and
spill frequency. We have no measurements of a unified implementation.

## One stack on every platform

**Every port uses the native stack for Python frames, including ports
without a JIT.** Enabling or disabling compilation leaves the interpreter's
stack model unchanged. An x86-64 port, for example, can run the interpreter
on a single stack before it has a code generator.

This makes a small amount of assembly part of porting the interpreter.
Each port must implement native entry and exit, interpreted frame allocation
and release, and transfer to an exception handler under its platform ABI.
Shared C++ retains argument binding, opcode dispatch, exception lookup and
root publication. The exact division into assembly routines can vary by ABI.

We accept that porting cost to avoid maintaining a separate dual-stack
fallback with different rules for when argument slots become writable,
where native callbacks allocate frames and how unwinding restores callers.

## The callee owns frame allocation

**The caller prepares the arguments and supplies a continuation. The callee
decides how much stack space to allocate, including zero.** A call site
needs the argument convention and an entry point. It should never need the
callee's local count, spill extent or frame shape.

The [current callee-owned convention](callee-owned-frame-convention.md)
gives each callee its own parameter slots. Today the caller still computes
the destination frame and writes those slots before choosing compiled entry.
The proposed interpreter reserves only the outgoing arguments. Once it
knows the function, it knows the parameter count even before binding.
The callee still owns the decision to allocate a frame.

- **Interpreted entry** adopts the outgoing area as its parameter slots
  and extends the stack for the header and below-FP storage.
- **Compiled entry** consumes the arguments according to its ABI. For a
  register-only call the adapter releases the outgoing area before jumping
  to the compiled body. An eligible leaf can return directly.

The callee releases what it allocated. The caller resumes without having to
distinguish these cases. The interpreter can supply bound arguments as a
vector to either entry path. Compiled callers can use the compiled ABI
directly.

## Where C++ gives up the stack

Consider two consecutive handlers in the same Python function. On AArch64
the proposed layout during execution of the first handler is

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

At dispatch the next handler gets the same entry stack pointer. On entry
to an interpreted callee, its thunk reserves a new persistent frame below
that boundary. While C++ is running, the VM must never write prospective callee
slots into the area Clang can use for spills or ABI red-zone storage.

This depends on three distinct properties.

- [Clang's `musttail`](https://clang.llvm.org/docs/AttributeReference.html#musttail)
  requires a tail transfer. The current handler's local lifetimes end before
  the transfer. A pointer into a local argument array or a local root cannot
  carry state across it.
- CloverVM uses one [six-argument dispatch signature](../src/runtime/interpreter.cpp#L72-L102).
  Its register-only mapping on the target ABI lets us specify an exact stack
  position at assembly entry. Verify that mapping for each supported compiler
  and target. `musttail` alone does not specify register assignments or stack
  argument areas.
- `preserve_none` reduces register preservation work. It makes no promise that
  a handler is frameless or that interpreter registers survive a C++ return.
  [Hot handler frame checks](../tools/check_opcode_frames.py) remain useful
  for performance. Correctness must also hold for a handler that spills.

Moving `sp` inside ordinary C++ inline assembly would leave Clang addressing
its own frame under invalid assumptions. Use standalone assembly routines
with explicit entry and exit conventions. Generating all bytecode handlers
or writing them in assembly would give more control than this design needs.

## Machine frame record and bytecode state

Use a direct compiled call as the baseline. A caller supplies a machine
return address. A framed callee saves it beside the previous native FP.
Returning follows that address whether it leads to generated code or an
interpreter resume routine. A frameless leaf needs neither slot.

The [current header](../src/bytecode/code_object.h#L505-L509) has four
words. Keep the last two at predictable offsets in interpreted frames only.
Together these two words are the interpreter's **bytecode state**.

| Slot | Current interpreted entry | Proposed interpreted frame |
|---|---|---|
| `fp[0]` | Previous managed FP | Previous native FP |
| `fp[1]` | Reserved for compiled return, initialized to `not_present` | Incoming machine return address |
| `fp[2]` | Tagged caller code object | This function's tagged code object |
| `fp[3]` | Caller bytecode continuation | This function's suspended bytecode PC |

The callee's assembly entry stub initializes all four words once, before
dispatching to C++. It saves the previous FP and incoming machine return
address, stores the callee's tagged code object and sets the saved PC to
the empty sentinel. While the function runs, the live PC is in a register.
At a safepoint the active frame's PC comes from the safepoint record,
including at the first `Enter` poll.

The calling instruction knows its bytecode continuation. Immediately
before the tail call to the shared stub, the instruction writes that PC to
the caller's own `fp[3]`, regardless of which engine the target enters.
If A calls B and then C, A overwrites the same slot before each call.
Only a suspended caller uses this slot, so returning needs no clearing
store. A can be scanned and resumed even if B never allocates a frame.

A compiled-to-compiled call needs no fixed bytecode state. An exit that
materializes an interpreted frame must establish that state before the
walker can see it. The precise PC representation remains open. A raw
pointer must stay valid or be repaired when code moves. An offset can be
resolved against the repaired code object.

## Reserve after resolution, before binding

**Every interpreted caller reserves the outgoing argument area after
resolving the function and before binding.** This applies even on an exact
positional cache hit and regardless of which engine executes the callee.
The reservation size comes from the target's padded parameter count.
A zero-sized reservation follows the same protocol and leaves SP unchanged.

For example, `f(1)` calling `def f(a, b=2, c=3)` supplies one value but
needs three bound slots plus one word of alignment padding on AArch64.
Even when the counts match, the caller's source slots may be in the middle
of its frame. With unconditional reservation, interpreted entry always
finds the arguments in their final locations.

1. **Resolve in C++.** Evaluate arguments and finish any iterable expansion,
   mapping callbacks and string-subclass normalization. Resolve the callable
   to a function and optional receiver. These operations can run Python.
   At this point the target signature fixes the number of bound slots,
   including defaults and one slot for each declared collector.
2. **Reserve in assembly.** Tail-call a reservation routine so Clang releases
   the handler's temporary frame. Check the stack limit and lower SP by the
   padded parameter size. Keep the caller FP and current instruction intact.
   Branch to the binding continuation with access to the reserved area.
3. **Bind in C++.** The call variant validates or applies its binding plan,
   builds collectors and writes the normalized arguments directly into the
   reserved slots. Keep the source operands intact. Clear any alignment
   padding to `not_present`. On success save the caller's bytecode
   continuation and tail-call the shared stub.
4. **Transfer in assembly.** The stub receives a function and a complete
   descending vector. It has no knowledge of keywords, defaults, receiver
   binding or expansion. The selected entry consumes the reservation.

The [binding paths](function-call-adaptation.md) deliberately isolate Python
callbacks before reservation. From reservation through consumption there
is **no Python re-entry and no serviced safepoint**. Allocating a tuple or
dictionary can request collection. Leave it pending. In particular,
[expanded binding](../src/runtime/expanded_call.cpp#L149-L249) constructs
collectors before filling the destination slots. The collector never has
to scan a partially filled reservation. No per-thread scratch buffer is
needed.

On binding failure, release the reservation and restore the original
caller SP before propagating the exception at the call instruction. The
same cleanup applies if the callee cannot reserve its remaining frame.
The caller remains the active frame until entry commits. Preserve the
[existing pending-poll rule](../src/runtime/interpreter.cpp#L1164-L1183)
by routing a pending collection through interpreted entry. Any tiering or
compilation path must respect the same interval.

## Cache the adaptation entry at the call site

**On a guard hit, the opcode tail-calls the reservation routine selected
when the inline cache was populated.** Each routine reserves the padded
argument area and branches directly to its C++ binding continuation.
The choice of entry identifies the continuation, so the first tail call
needs no extra continuation argument or second dispatch by adaptation kind.

Today [positional cache construction](../src/runtime/interpreter.cpp#L1326-L1361)
classifies the call using the resolved function and receiver-adjusted
argument count. Use that classification once to select an entry with the
opcode handler signature. For example, a guard hit could follow one of
these paths.

| Cached adaptation | Assembly entry | Direct branch to C++ |
|---|---|---|
| Exact positional | `reserve_exact` | Copy the supplied arguments |
| Positional with defaults | `reserve_defaults` | Copy arguments and fill the missing suffix |
| Full positional adaptation | `reserve_full` | Prepare collectors and bind the full signature |
| Explicit keywords | `reserve_keywords` | Apply the guarded keyword plan |

The entries can share one assembly macro with different branch targets.
The baseline keeps binding in C++. On a miss, resolve the target and
select a valid entry before using it. An uncached call can select a
generic entry directly. Where the binding plan depends on dynamic inputs,
the continuation still validates those inputs. A cached routine alone
cannot establish that expanded keyword names match.

The two indirect transfers answer different questions.

```text
Guarded call site
    musttail via cache.adaptation_entry     How should this call bind?
        reserve slots
        branch directly to C++ binder
        musttail to shared call stub
            call via target entry           Which engine executes it?
```

The adaptation entry depends on the guarded call shape and signature.
A change of execution tier alone leaves it valid. Rebuild it with the
binding data when the guard fails. The target entry can change independently.

The [current positional cache](../src/bytecode/code_object.h#L236-L247)
stores a resolved function and a duplicate code object pointer. Keep the
function, [guard](../src/runtime/call_target.h#L53-L62), supplied count
and receiver binding. Replace the duplicate pointer with the native
adaptation entry and encode the strategy in that choice of entry. With
the current 64-bit field sizes this should keep the cache at 48 bytes.
The collector must trace the function and exclude the native entry pointer.
The shared call stub obtains the target code object through
[the function](../src/object_model/function.h#L152).

The first tail transfer still needs a convention for the resolved receiver
and any source values currently held in C++ locals. No pointer into a
discarded handler frame can cross it. A plan built after reservation need
only survive until the final argument write.

### Optional fused reservation and binding

For a measured hot shape, the cache could select a stub that both reserves
and fills the area. An exact two-argument stub could check stack space,
load the descending source pair, store it with a pre-indexed 16-byte SP
decrement and branch straight to the shared call stub after saving the
bytecode continuation. It still reserves the full area. Compare this with
the generic reservation and C++ binder before adding per-arity variants.
Keep the same failure, padding, root and continuation rules.

## Interpreter call stub convention

The calling opcode resolves the callable to a function, prepares its bound
arguments and saves its own bytecode continuation. It can then reuse the
[exact opcode signature](../src/runtime/interpreter.cpp#L72-L79) for a
`musttail` transfer to one shared assembly stub. The types stay the same.
The baseline has two logical call inputs, the resolved function and a
pointer to the first bound argument. The dispatch table and thread remain
execution context. The stub obtains the target code object and arity itself.

| C++ type | [AArch64 register](../src/jit/aarch64_jit_entry.S#L9-L24) | Opcode dispatch | Call stub entry |
|---|---|---|---|
| `Value` | `x20` | Accumulator | Tagged target function |
| `Value *` | `x21` | Current FP | First bound argument, or null for zero arguments |
| `const uint8_t *` | `x22` | Bytecode PC | Unused, pass null |
| `void *` | `x23` | Dispatch table | Dispatch table |
| `CodeObject *` | `x24` | Current code object | Unused, pass null |
| `ThreadState *` | `x25` | Active thread | Active thread |

After Clang removes the handler's temporary frame, `x29` already identifies
the interpreted caller and `sp` marks the low end of the reservation.
That frees `x21` to carry the vector. The saved continuation frees `x22`. Keep the function
itself because closures sharing a code object can capture different values.

Argument `i` lives at `first_argument[-i]` for a signed index `i`. The
target signature supplies the length after binding, including defaults
and any tuple or dictionary parameters. The number supplied at the call
site can differ. For an odd bound count, the lowest reserved word holds
padding and is excluded from the logical argument count.

For hot call sites, prioritize direct JIT-to-JIT calls that keep arguments
in ABI locations and avoid the interpreter's reservation and binding path.
Keep the general interpreter competitive by measuring short calls against
the current implementation, including on ports without a JIT.

Borrowing a contiguous source span on a fixed-arity hit is a possible
future optimization for compiled targets. It would require a distinct
entry path that never adopts or releases the caller's source slots.
Measure the cost of reservation and copying before adding that path.

### Selecting the execution engine

The stub loads the target code object from the function into `x24`. In the
sketch it loads an interpreter-call entry pointer from that object and
issues `blr` through it. Both targets receive the
same vector convention and return a tagged result in `x0`.

- **Interpreted target.** The generic thunk adopts the populated slots
  in place. No second copy is needed.
- **Compiled target.** A JIT entry thunk loads the bound arguments into
  `x0` through `x7` and tail-branches to the compiled body, preserving the
  return address set by `blr`. For two arguments, `ldp x1, x0, [x21, #-8]`
  loads the descending pair in argument order. Restore SP by the padded
  argument size after the loads and before the tail branch. Until the
  overflow ABI is defined, arities above eight use interpreted entry.

The vector entry and the direct compiled entry have different contracts.
A compiled caller that already has its arguments in registers can bypass
the vector thunk. The pointer location, publication and invalidation rules
remain open. A port without a JIT needs only the interpreted path.

## One AArch64 call, from dispatch to return

Take an exact fixed-arity cache hit in `caller`, with both functions
interpreted and no pending safepoint.

```python
def add(a, b):
    return a + b

def caller(x, y):
    return add(x, y) * 2
```

The interpreted caller has already saved its own incoming LR in its
frame. The call below creates a new LR for `add`.

### 1. Resolve and reserve two slots

Keep the guards in [`op_call_positional`](../src/runtime/interpreter.cpp#L6118-L6146).
Today [the fixed-arity helper](../src/runtime/interpreter.cpp#L1751-L1771)
copies arguments below the caller's fixed extent. On a shared stack that
could overwrite the handler's saved registers. The cache hit instead
tail-calls `reserve_exact`. For `add`, the padded parameter count is two.
After checking space, the routine subtracts 16 bytes from SP and branches
directly to the exact positional binder. Clang can now use storage below the reservation.

### 2. Bind and call

The C++ continuation copies `x` and `y` into the two reserved slots at
the original SP minus 8 and 16 bytes respectively. Those are already the
final locations of `a` and `b` for interpreted entry. The five-byte call
instruction finishes with the following handoff.

```cpp
fp[3] = encode_frame_payload_ptr(pc + call_instr_len);
MUSTTAIL return interpreter_call(function.raw_value(), first_bound_argument,
                                 nullptr, dispatch, nullptr, thread);
```

The stub needs no knowledge of the instruction length. Its machine call
establishes the same resume address for either execution engine.

```asm
interpreter_call:
    // Symbolic field loads omit any required pointer tag adjustments.
    ldr     x24, [x20, #function_code_object]
    ldr     x16, [x24, #interpreter_call_entry]
    blr     x16
.Lresume_interpreter:
    ldp     x24, x22, [x29, #16]
    // Decode the repaired code object and reconstruct dispatch.
    mov     x21, x29
    mov     x20, x0
    b       resume_after_interpreted_call
```

This sketch assumes a stable bytecode pointer and a preserved thread
register. The call site must preserve or recover the thread independently
of any registers the target can clobber. The address immediately after
`blr` identifies a suspended interpreted caller to the stack walker.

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

The following sketches show register lifetimes for ordinary Apple arm64.
They omit platform unwind directives and use symbolic field names. The
stack limit check and any required probing must complete before committing
stores.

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
    // Load the entry bytecode PC into x22 and dispatch to Enter.
    b       op_enter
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

## Frameless leaf JIT functions

Supporting frameless leaves is an explicit goal of the calling convention.
Consider the same `add` compiled for a guarded fast path with both operands
in registers. If the path needs no spills, nested calls or published frame,
it should be able to return the result through `x0` with `ret` using the
incoming `x30`. SP and FP stay untouched. Neither the caller nor an entry
adapter should have reserved a Python frame on its behalf.

This goes beyond omitting an LR save in an already allocated frame. It
follows the JIT's [demand-driven frame state](aarch64-jit-calling-convention.md#desired-direction-demand-driven-frame-state)
direction. A leaf with spills may need stack space. A cold path that calls
a helper may need to save LR even if the successful path does neither.

Suppose the arithmetic guard fails. The side exit cannot assume a header
at the current FP, which still belongs to the caller. Before reusing any
live inputs it must secure the values needed for recovery, including the
caller's continuation and the callee's bytecode state. An exit into the
interpreter must check space, materialize the callee's frame and establish
its return path before publishing it. The size and cost of that recovery
belong to the exit path.

The open question is which values stay live in registers and which can be
derived from the return site or compiled PC. A safepoint or exception must
still be able to identify the logical activation and its roots. Until a
path can meet those requirements, it needs a frame.

## Addressing JIT spills from SP

For compiled functions with frames, use the interpreter's stack geometry.
Reserve the full aligned frame before using its slots and keep `sp` at the
low end during ordinary compiled execution. Use FP for the header and
parameters and count up from SP for spills. C++ opcode handlers can keep
using their explicit FP because Clang may move SP inside a handler.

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

Keep the allocator's FP-relative byte offsets and the transition program's
existing slot identities. Once the physical frame size is final, the
backend can compute the displacement at compile time.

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

## Crossing the JIT boundary

A Python call starts a logical activation. Changing how that function
executes preserves the activation, even if the transition has to create
its first physical frame. A native helper temporarily extends the stack
below the current SP.

Today the [AArch64 entry thunk](../src/jit/aarch64_jit_entry.S#L146-L159)
saves a native link in a separate 16-byte record, loads arguments from
`x21`-relative slots and calls compiled code. On a normal return it moves the
result from `x0` to `x20` and restores the link. On a
[side exit](../src/jit/aarch64_jit_entry.S#L160-L221) it must dispose of that
native record while keeping the managed activation. The interpreter and JIT
already [overlap their slot storage](jit-register-allocation.md#managed-jit-frame).
The opportunity is to share the physical lifetime and return path too.

| Transfer | What a shared frame could simplify | Work that remains |
|---|---|---|
| Interpreter calls compiled Python | Select compiled entry before allocating an interpreter frame. | Bind arguments, honor entry polls and let the compiled callee reserve any required storage. |
| Compiled Python returns to interpreter | Resume at the same caller continuation whether the callee needed a frame or not. | Adapt the result register and reconstruct dispatch state that generated code may clobber. |
| Compiled code exits to bytecode in the same function | Reuse compatible storage where present, materializing missing state on exit. | Capture live values, provide a complete destination frame, run the [transition program](jit-transition-program.md) and restore dispatch and return state. |
| Compiled code calls a native helper | Use the platform stack directly below the compiled frame for outgoing arguments and native scratch. | Honor ABI clobbers, preserve live values and LR, and publish roots when the helper may collect or re-enter. |

For example, a compiled function could address its spills through `sp`,
reserve outgoing stack arguments below its fixed extent, issue `bl` to a
native helper and recover the same frame on return. The helper can build
ordinary C++ frames. Existing bounded native calls already use the platform
ABI. The benefit for more general calls is having one allocation boundary
across spills, outgoing arguments and native re-entry. A caller-saved value
still needs preservation. A tagged spill still needs a description at a
safepoint, and a moved value must be reloaded from its repaired location.

The caller-side machine call gives the saved link one meaning across
engines. The [non-leaf JIT convention](aarch64-jit-calling-convention.md)
already preserves incoming LR. A side exit must carry that link into the
recovered frame. If the compiled spill extent exceeds the interpreter's
slot count, settle the new SP only after consuming all recovery inputs.
The next call must see the expected interpreter frontier.

## Native calls, callbacks and precise collection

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
already distinguish normal and exceptional exits. Both can plausibly remain
C++ returns if the adapter supplies the right ABI return point and expects
a C++ result. The adapter then restores native state. The exception marker
belongs at that boundary. Python exceptions must give the native caller a
chance to run cleanup and propagate pending state before an outer Python
handler is considered.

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
| Known interpreter resume site | Visit and repair the fixed tagged code slot, then use the code object's layout to locate parameters, locals, temporaries and any saved continuation value as in the [current walker](../src/memory/managed_frame_roots.h). Exclude raw PCs and native links. |
| Compiled call site | Use the machine PC to select a precise reference map describing live roots and their writable locations. No fixed interpreter slots are required. |
| Native code | Follow the native chain without treating arbitrary spills as tagged values. Visit [registered native roots](native-rooting-policies.md) independently. |

A return into a C++ opcode helper may identify temporary native storage.
Every path that can collect needs a recognizable managed resume site or
explicit safepoint metadata locating the Python frame. Verify this for
helper calls made inside handlers as well as for the assembly call thunk.
The walk locates frames. It does not remove the need to publish live
register roots or reload repaired values after re-entry.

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

Keep [the existing exception-table search](../src/runtime/interpreter.cpp#L620-L653).
It checks the raising instruction, then each caller's call site using the
saved continuation PC minus one byte. An in-frame catch discards no Python
frames. If D raises through C and B into A, find A first, then transfer
directly to its handler. Do not make every successful return test an
exception marker.

The search determines the logical target. The search handler releases its
temporary storage by tail-calling assembly. That routine restores the
target SP, FP, interpreter registers and machine continuation. In the
AArch64 sketch, B's saved machine address identifies A's normal resume
site. On an exceptional transfer, resume A at its handler bytecode instead.
A's own saved LR remains intact for its eventual return. Never skip live
C++ cleanup or a native entry boundary.

Machine return prediction is a reason to try matching hardware calls and
returns. Its performance benefit is unmeasured. The proposed walker also
uses those machine continuations to classify suspended callers. A software
call scheme using branches between interpreted frames would need another
way to identify those callers.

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

A hardware `call` places its return address at `[rsp]`. Tail dispatch by
`jmp` leaves it there. Under the [System V ABI](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/low-level-sys-info.tex)
the ordinary register-only handler enters with `rsp + 8` aligned to 16 bytes.
The active return slot sits below the managed storage. Derive the allocation
boundary accordingly. On [Windows x64](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)
account for native home space, stack arguments and unwind restrictions.
Verify Clang's dispatch convention independently of the platform C ABI.

With [CET shadow stacks](https://docs.kernel.org/arch/x86/shstk.html) active,
a hardware call also creates a protected return record. Restoring only RSP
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

## What would establish feasibility?

Small Apple Clang 21 probes with a six-argument `preserve_none` handler,
an ordinary helper call and a `musttail` transfer showed the expected
teardown. Linux x86-64 popped its saved register before `jmp`. Windows
x64 released 40 bytes before `jmp`. An arm64e probe restored FP/LR and
authenticated LR before branching. These were compiler output checks only.

The most useful next experiment would be one nested interpreted call with
a deliberately spilling handler and a native helper. Observe SP at each
handoff, verify both return addresses, and compare the generated instructions
with the existing cached call. Then address the decisions the example omits.

- **Interpreter-only ports.** Run nested calls, native re-entry, collection
  and multi-frame exception handling on each ABI without a JIT backend.
  Verify that the stack transitions work independently of compiled entry.
- **Cached adaptation.** Exercise hits, misses and guard invalidation for
  exact, defaulted, collector and keyword calls. Change the execution tier
  under a valid guard and verify the same binder reaches the new target.
  Check the cache layout and GC scanner. Compare the indirect tail call
  with the existing predictable fixed-arity branch before judging its cost.
- **Argument reservation.** Check that exact positional hits reserve the
  same area for interpreted and compiled targets. Trace zero and odd
  arities, defaults, receiver insertion, keywords, expansion and operator
  calls. Verify that binding and interpreted entry use identical slot
  addresses. Check SP after failed binding, stack exhaustion and each
  return path. Force a collection
  request during collector construction and verify that the first serviced
  poll sees the complete frame.
- **Frameless leaf.** Exercise the same call site with interpreted and
  compiled targets. Inspect both sides of the call for eager frame setup.
  Verify that the compiled leaf leaves SP and FP unchanged on success.
  Force a guard exit, collect after materialization, then return to the
  caller and verify that execution resumes at the right instruction.
- **Frame and link ownership.** Trace native → Python → native → Python,
  interpreted → compiled → native, and a side exit followed by another call.
  Include a compiled frame larger than its interpreted form. Verify platform
  unwinding, every live return address and GC repair of suspended callers.
- **Stack walking.** Force collection inside a spilling opcode handler and
  across recursive native callbacks. Check that the walk finds each managed
  caller once, repairs its live roots and stops at the VM entry. Include
  mixed interpreter and JIT callers and a native frame without a usable link
  to verify the limit of the supported paths.
- **Exceptional transfer.** Exercise local catches, multi-frame catches,
  cleanup handlers, re-raise, callbacks and return from the catching frame.
  Test protected return counts around 255 and 256 and beyond 510 on enabled
  hardware. Include stack exhaustion with enough space to raise safely.
- **Cost and correctness.** Compare matched Release builds for short calls,
  recursion, native helpers, JIT entry and exits, spills and code size.
  Inspect dispatch assembly and run opcode frame checks. Keep regular Debug
  coverage and separate Release forced-reclamation runs at entry, return
  and re-entry. Measure the register gain against extra transition work.

The current dual-stack contracts remain in force. The main open questions
are receiver and operand transport, collecting calls inside handlers,
and which native paths each port can guarantee are walkable.
