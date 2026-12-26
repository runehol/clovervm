# A single stack for the CloverVM interpreter and JIT

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Draft |
| Implementation | Not started |
| Scope | Sharing the native stack between Python frames, generated code and C++ on AArch64 and x86-64 |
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

## The callee owns frame allocation

**The caller prepares the arguments and supplies a continuation. The callee
decides how much stack space to allocate, including zero.** A call site
needs the argument convention and an entry point. It should never need the
callee's local count, spill extent or frame shape.

The [current callee-owned convention](callee-owned-frame-convention.md)
gives each callee its own parameter slots. Today the caller still computes
the destination frame and writes those slots before choosing compiled entry.
Here we move the allocation decision across the call boundary. The caller
can still provide outgoing stack arguments required by the ABI. That space
is independent of the target's private frame size.

For example, after the same successful argument checks, a call to `add(x, y)`
could reach either of two entries.

- The **interpreter entry thunk** acts as the callee's prologue. It checks
  the stack limit, reserves the interpreter frame, places the arguments in
  their slots and enters bytecode.
- The **compiled entry** consumes arguments according to the compiled ABI.
  Its prologue reserves only the storage required by that implementation.
  An eligible leaf can compute the result and return directly.

The callee releases what it allocated. The caller resumes without having to
distinguish these cases. The exact argument registers and any adapters
between engines remain open. A shared register prefix could let compiled
code consume arguments directly, while an interpreter-specific entry could
copy from the caller's existing slots.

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

## One AArch64 call, from dispatch to return

Take an exact fixed-arity cache hit in `caller`, with both functions
interpreted and no pending safepoint.

```python
def add(a, b):
    return a + b

def caller(x, y):
    return add(x, y) * 2
```

The [existing interpreter ABI](../src/jit/aarch64_jit_entry.S#L9-L24) passes
the accumulator in `x20`, frame pointer in `x21`, bytecode PC in `x22`, dispatch
table in `x23`, code object in `x24` and thread in `x25`. At the start of
`CallPositional`, `x30` holds the machine continuation for the current
invocation of the interpreter. The bytecode continuation is the instruction
after the five-byte call. These two continuations serve different purposes.

### 1. Resolve the target in C++

Keep the guards in [`op_call_positional`](../src/runtime/interpreter.cpp#L6118-L6146).
Today [the fixed-arity helper](../src/runtime/interpreter.cpp#L1751-L1771)
copies arguments directly below the caller's fixed extent. On a shared stack
that could overwrite the call handler's own saved registers. Stop before the
first store and tail-call the callee's interpreter entry thunk.

One possible baseline for this exact case is to leave the caller PC and FP
intact and pass the guarded function in the accumulator. The routine can
recover the target layout from the function and the argument source from the
instruction. This trades reloads for a simple handoff. No extra scratch
register survives a C++ tail call by convention. We still need to choose the
transport for the general case.

### 2. Reserve the frame in the callee's assembly entry thunk

Let `P` be the padded parameter count and `L` the padded slot count below FP,
including any continuation pair. [CodeObject](../src/bytecode/code_object.h#L606-L642)
already records the two extents in eight-byte slots. With `sp` at the caller's
low address, the new FP is `sp - 8 * (P + 4)` and the new SP is `new_fp - 8 * L`.
For `add`, the header starts 48 bytes below the old SP.

```text
Higher addresses
    caller's lowest slot
    ─────────────────────────── old sp
    a                           new_fp[5]
    b                           new_fp[4]
    caller's next bytecode PC   new_fp[3]
    tagged caller CodeObject    new_fp[2]
    saved incoming x30          new_fp[1]
    previous x29                new_fp[0]  ← new x29
    add's slots below FP
    ─────────────────────────── new sp
Lower addresses
```

The following sketches show register lifetimes for ordinary Apple arm64.
They omit platform unwind directives and use symbolic field names. The
routine itself obtains the target in `x9` from the agreed inputs. The stack
limit check and any required probing must complete before committing stores.

```asm
    // x21, x22 and x24 still describe caller.
    ldr     w10, [x9, #above_fp_slots]
    ldr     w11, [x9, #below_fp_slots]
    sub     x12, sp, x10, lsl #3
    sub     x13, x12, x11, lsl #3
    // Check proposed x13 against the usable stack limit.
    mov     sp, x13
    stp     x29, x30, [x12]
    mov     x29, x12
    bl      initialize_and_enter
.Lreturned:
    // Reached when add executes Return.
```

The `bl` installs `.Lreturned` in the link register. The previous link is
safe in the new header. Each nested call repeats this sequence.

### 3. Bind arguments and execute in C++

The C++ initializer needs an explicit way to find the new frame. For this
case it can recompute it from the caller FP, caller code and target layout
using the existing frame helpers. Reading the live hardware `x29` from inside
C++ would be unreliable because Clang may already have pushed another frame.

Copy `x` and `y` from the still-live caller slots, write the tagged caller
code and bytecode continuation, and clear any parameter padding. Split
[`initialize_frame_header`](../src/runtime/interpreter.cpp#L470-L494) so it
doesn't overwrite the saved link with `not_present`. Set the accumulator to
the function, install the callee FP, PC and code, and tail-dispatch to
[`Enter`](../src/runtime/interpreter.cpp#L3499-L3521).

Preserve the [existing entry protocol](callee-owned-frame-convention.md).
Finish any allocating preparation before committing the frame. No safepoint
or Python callback may observe a partially initialized callee. `Enter` clears
the slots below FP and polls with a complete frame. The arithmetic and load
handlers continue to tail-call one another in C++.

### 4. Return through the trampoline

At `Return`, the result is in `x20`. A dedicated assembly handler entered by
tail dispatch could be as small as

```asm
op_return:
    ret
```

This returns to `.Lreturned` with the interpreter arguments still in their
dispatch registers. A plain C++ `return accumulator` would use the ABI result
register and leave the other argument registers unspecified. The one-instruction
version assumes every path into this handler has the matching machine
continuation, including re-entry after a side exit or exception.

One possible teardown uses the callee's above-FP extent while `x24` still
identifies the callee. This avoids waiting for the caller code load to
compute the caller's SP.

```asm
.Lreturned:
    ldr     w10, [x24, #above_fp_slots]
    add     x11, x29, x10, lsl #3
    ldp     x24, x22, [x29, #16]
    // Decode tagged caller CodeObject in x24 using Clover's representation.
    ldp     x29, x30, [x29]
    mov     x21, x29
    mov     sp, x11
    b       resume_after_interpreted_call
```

All callee loads precede release of its storage. The restored `x30` belongs
to the caller. The restored `x22` points at its next bytecode. The C++ resume
handler keeps the [return safepoint poll](../src/runtime/interpreter.cpp#L7411-L7422)
and dispatches with the result in the accumulator. Execution continues with
the multiplication. **Ordinary Python returns perform no exception check.**

```text
caller CallPositional    C++       guard and tail-call
    frame entry          assembly  reserve, save FP/LR, bl
        initializer      C++       bind and tail-dispatch
        Enter, body      C++       ordinary threaded execution
        Return           assembly  ret
    .Lreturned           assembly  restore caller and branch
caller resume            C++       poll and dispatch
```

This example bounds the assembly needed for one path. It does not establish
an instruction budget for the complete interpreter.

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

Two details prevent simply substituting `x29` for `x21`.

1. **Who owns the link?** The example saves the caller's incoming LR in
   `fp[1]` before `bl`. Today's [non-leaf JIT convention](aarch64-jit-calling-convention.md)
   saves the compiled function's own incoming LR in that same word. These
   can be two different addresses. Decide where the machine call happens
   and which continuation is live across a helper call before sharing the
   exit sequence. Overwriting either link would break nested returns.
2. **Where is SP on recovery?** For a framed callee the spill extent can exceed the
   interpreter's slot count. Either retain a known common extent or restore
   the interpreter extent after consuming all recovery inputs. The next
   interpreted call must agree with that choice. The current bounded entry
   for up to eight logical parameters does not settle direct compiled calls,
   stack arguments or switching an already running loop into compiled code.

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

The [precise walker](../src/memory/managed_frame_roots.h) follows managed
links and visits designated slots. It can skip intervening native storage if
it can still find the previous Python frame. At a callback the previous
native FP may point into C++ while the previous managed FP points to A.
One word cannot encode both links in general. An adapter could carry the
managed link separately. Decide this together with the stack sentinel,
stack bounds, native unwind information and the rule for publishing
suspended callers. Keep [native roots](native-rooting-policies.md) visible
and reload them after re-entry. Arbitrary C++ spills are never GC roots.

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
AArch64 sketch, the link saved in B belongs to A's active dispatch. A's own
header contains the link for A's caller. Recover the correct link before
releasing B, or arrange a fresh call into the resumed dispatch. A later
`Return` from A must still reach the right trampoline. Never skip live C++
cleanup or a native entry boundary.

Machine return prediction is a reason to try matching hardware calls and
returns. Its performance benefit is unmeasured. A separate decision is
whether to use a hardware call per interpreted invocation at all. Software
calls could adjust SP and branch between Python frames, keeping a hardware
call only at native entry. That reduces protected return-stack bookkeeping
but still requires valid handler entry state and a convention for compiled
calls. Either choice allows a single physical data stack.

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

- **Argument transport.** Trace defaults, receiver insertion, keywords,
  expanded arguments, collectors and operator continuations. Identify which
  prepared values survive the tail call, who roots them and when each
  destination becomes writable. Compare reloads against staging or an
  additional copy. Avoid imposing allocation on the fixed-arity path.
- **Frameless leaf.** Exercise the same call site with interpreted and
  compiled targets. Inspect both sides of the call for eager frame setup.
  Verify that the compiled leaf leaves SP and FP unchanged on success.
  Force a guard exit, collect after materialization, then return to the
  caller and verify that execution resumes at the right instruction.
- **Frame and link ownership.** Trace native → Python → native → Python,
  interpreted → compiled → native, and a side exit followed by another call.
  Include a compiled frame larger than its interpreted form. Verify platform
  unwinding, every live return address and GC repair of suspended callers.
- **Exceptional transfer.** Exercise local catches, multi-frame catches,
  cleanup handlers, re-raise, callbacks and return from the catching frame.
  Test protected return counts around 255 and 256 and beyond 510 on enabled
  hardware. Include stack exhaustion with enough space to raise safely.
- **Cost and correctness.** Compare matched Release builds for short calls,
  recursion, native helpers, JIT entry and exits, spills and code size.
  Inspect dispatch assembly and run opcode frame checks. Keep regular Debug
  coverage and separate Release forced-reclamation runs at entry, return
  and re-entry. Measure the register gain against extra transition work.

The current dual-stack contracts remain in force. The first design decision
is the call handoff and ownership of the saved link. Those determine how
much assembly the other paths need and whether the JIT can share the same
entry and exit machinery.
