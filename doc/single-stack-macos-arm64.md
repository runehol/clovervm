# macOS ARM64 dispatch assembly

| Field | Value |
|---|---|
| Document type | Investigation |
| Status | Accepted |
| Implementation | N/A |
| Scope | Stage 1 macOS ARM64 dispatch and tail-call assembly before single-stack activation |
| Owning layers | Interpreter dispatch and the compiler ABI probe |
| Validated against | [`b936c4c7`](https://github.com/runehol/clovervm/commit/b936c4c759ef8b127550a33443f5661c5cdbe774) (2026-12-31) |
| Supersedes | N/A |

[Stage 1 baseline](single-stack-implementation-plan.md#abi-probe-results)
at `b936c4c7` on an Apple M4, macOS 27.2.1, Apple Clang 21.0.0
(`clang-2100.5.3.3`). Release used `-O3 -DNDEBUG -fno-exceptions
-fno-omit-frame-pointer` with automatic JIT compilation off. The ABI
probe passed. Addresses in the interpreter object are section offsets.
Probe addresses are from the linked executable.

## Spilling opcode

[CallIntrinsic1](https://github.com/runehol/clovervm/blob/b936c4c759ef8b127550a33443f5661c5cdbe774/src/runtime/interpreter.cpp#L6826-L6834) in the original
two-stack interpreter keeps its managed FP in `x21` and thread in `x25`.
The narrow handler allocates 32 bytes on the native stack, links `x29`
to the saved FP/LR pair at `sp + 16` and spills the dispatch target at
`sp + 8`. It passes the thread in `x0` to the native call at `0x8334`.
Before `br x0` it recovers FP, LR and the original 16-byte-aligned SP.

~~~asm
op_call_intrinsic1 (layout 2916):
    82e4:  sub  sp, sp, #0x20
    82e8:  stp  x29, x30, [sp, #0x10]
    82ec:  add  x29, sp, #0x10
    82f0:  mov  w8, #0x2                ; =2
    82f4:  ldrb w9, [x22, #0x2]!
    82f8:  ldr  x0, [x23, x9, lsl #3]
    82fc:  str  x0, [sp, #0x8]
    8300:  ldurb    w9, [x22, #-0x1]
    8304:  str  x21, [x25, #0x490]
    8308:  str  xzr, [x25, #0x498]
    830c:  str  x8, [x25, #0x4a0]
    8310:  str  x24, [x25, #0x4a8]
    8314:  ldr  x8, [x24, #0x1d0]
    8318:  ldr  x8, [x8, x9, lsl #3]
    831c:  ldr  w9, [x24, #0x58]
    8320:  add  w9, w9, #0x1
    8324:  and  w9, w9, #0xfffffffe
    8328:  add  x9, x21, w9, sxtw #3
    832c:  ldr  x1, [x9, #0x18]
    8330:  mov  x0, x25
    8334:  blr  x8
    8338:  mov  x20, x0
    833c:  ldr  x0, [sp, #0x8]
    8340:  ldp  x29, x30, [sp, #0x10]
    8344:  add  sp, sp, #0x20
    8348:  br   x0
~~~

## Simulated interpreter frame

The [assembly entry](https://github.com/runehol/clovervm/blob/b936c4c759ef8b127550a33443f5661c5cdbe774/tests/interpreter_abi_probe.S) saves the genuine
caller FP and LR at `[x29]` and `[x29 + 8]`, then installs the trapping
marker in `x30`. The [C++ handlers](https://github.com/runehol/clovervm/blob/b936c4c759ef8b127550a33443f5661c5cdbe774/tests/interpreter_abi_probe.cpp#L62-L72)
receive six arguments in `x20` through `x25`, with the thread last.
Both handlers spill the accumulator and link their own 32-byte frames.
Inside `native_step`, the helper's saved FP leads to the handler record,
which pairs the interpreter FP with the marker.

| Tail transfer | Target | State at the branch |
|---|---|---|
| Opcode, indirect `br x0` | Reservation | SP restored and aligned to 16 bytes, interpreter FP in `x29`, marker in `x30`, thread in `x25` |
| Binder, direct `b` | Transfer | Same state because this probe reserves zero argument slots |

The final stub discards the marker by restoring the genuine FP/LR pair
before returning. The listings include every instruction in the selected
symbols, ordered by the first visit along the successful path.

~~~asm
_cl_probe_start:
100001294:  stp x29, x30, [sp, #-0x10]!
100001298:  mov x29, sp
10000129c:  adr x30, 0x100001338 <_cl_probe_marker>
1000012a0:  adrp    x9, 0x100008000 <__ZL11reservation>
1000012a4:  add x9, x9, #0x8
1000012a8:  add x9, x9, #0x0
1000012ac:  stp x20, x21, [x9]
1000012b0:  stp x22, x23, [x9, #0x10]
1000012b4:  stp x24, x25, [x9, #0x20]
1000012b8:  mov x10, sp
1000012bc:  stp x10, x29, [x9, #0x30]
1000012c0:  str x30, [x9, #0x40]
1000012c4:  b   0x100000db0 <_cl_probe_opcode>
~~~

~~~asm
_cl_probe_opcode:
100000db0:  sub sp, sp, #0x20
100000db4:  stp x29, x30, [sp, #0x10]
100000db8:  add x29, sp, #0x10
100000dbc:  str x20, [sp, #0x8]
100000dc0:  add x0, sp, #0x8
100000dc4:  bl  0x100000de0 <__ZL11native_stepPVx>
100000dc8:  adrp    x8, 0x100008000 <__ZL11reservation>
100000dcc:  ldr x0, [x8]
100000dd0:  ldr x20, [sp, #0x8]
100000dd4:  ldp x29, x30, [sp, #0x10]
100000dd8:  add sp, sp, #0x20
100000ddc:  br  x0
~~~

~~~asm
__ZL11native_stepPVx:
100000de0:  stp x20, x19, [sp, #-0x20]!
100000de4:  stp x29, x30, [sp, #0x10]
100000de8:  add x29, sp, #0x10
100000dec:  mov x9, x29
100000df0:  ldr x8, [x0]
100000df4:  add x8, x8, #0x8
100000df8:  str x8, [x0]
100000dfc:  ldr x8, [x9], #0x10
100000e00:  cmp x8, x9
100000e04:  b.lo    0x100000e54 <__ZL11native_stepPVx+0x74>
100000e08:  adrp    x19, 0x100008000 <__ZL11reservation>
100000e0c:  ldr x9, [x19, #0x40]
100000e10:  sub x9, x9, #0x10
100000e14:  and x10, x8, #0xf
100000e18:  cmp x10, #0x0
100000e1c:  ccmp    x8, x9, #0x2, eq
100000e20:  b.hi    0x100000e54 <__ZL11native_stepPVx+0x74>
100000e24:  ldp x20, x0, [x8]
100000e28:  bl  0x100001320 <_cl_probe_return_pc>
100000e2c:  ldr x8, [x19, #0x40]
100000e30:  cmp x20, x8
100000e34:  adrp    x8, 0x100001000 <_main+0x178>
100000e38:  add x8, x8, #0x338
100000e3c:  ccmp    x0, x8, #0x0, eq
100000e40:  b.ne    0x100000e54 <__ZL11native_stepPVx+0x74>
100000e44:  adrp    x8, 0x100008000 <__ZL11reservation>
100000e48:  ldr w9, [x8, #0xe0]
100000e4c:  add w9, w9, #0x1
100000e50:  str w9, [x8, #0xe0]
100000e54:  ldp x29, x30, [sp, #0x10]
100000e58:  ldp x20, x19, [sp], #0x20
100000e5c:  ret
~~~

~~~asm
_cl_probe_return_pc:
100001320:  mov x9, x30
100001324:  mov x30, x0
100001328:  xpaclri
10000132c:  mov x0, x30
100001330:  mov x30, x9
100001334:  ret
~~~

~~~asm
_cl_probe_reserve:
1000012c8:  adrp    x9, 0x100008000 <__ZL11reservation>
1000012cc:  add x9, x9, #0x8
1000012d0:  add x9, x9, #0x48
1000012d4:  stp x20, x21, [x9]
1000012d8:  stp x22, x23, [x9, #0x10]
1000012dc:  stp x24, x25, [x9, #0x20]
1000012e0:  mov x10, sp
1000012e4:  stp x10, x29, [x9, #0x30]
1000012e8:  str x30, [x9, #0x40]
1000012ec:  b   0x100000e60 <_cl_probe_binder>
~~~

~~~asm
_cl_probe_binder:
100000e60:  sub sp, sp, #0x20
100000e64:  stp x29, x30, [sp, #0x10]
100000e68:  add x29, sp, #0x10
100000e6c:  str x20, [sp, #0x8]
100000e70:  add x0, sp, #0x8
100000e74:  bl  0x100000de0 <__ZL11native_stepPVx>
100000e78:  ldr x20, [sp, #0x8]
100000e7c:  ldp x29, x30, [sp, #0x10]
100000e80:  add sp, sp, #0x20
100000e84:  b   0x1000012f0 <_cl_probe_transfer>
~~~

~~~asm
_cl_probe_transfer:
1000012f0:  adrp    x9, 0x100008000 <__ZL11reservation>
1000012f4:  add x9, x9, #0x8
1000012f8:  add x9, x9, #0x90
1000012fc:  stp x20, x21, [x9]
100001300:  stp x22, x23, [x9, #0x10]
100001304:  stp x24, x25, [x9, #0x20]
100001308:  mov x10, sp
10000130c:  stp x10, x29, [x9, #0x30]
100001310:  str x30, [x9, #0x40]
100001314:  ldp x29, x30, [sp], #0x10
100001318:  mov x0, x20
10000131c:  ret
~~~

~~~asm
_cl_probe_marker:
100001338:  brk #0
~~~

## Reproduce

From the repository root with a configured macOS ARM64 Release build,
run the following and select the first narrow `op_call_intrinsic1` and
the probe symbols above. Addresses can change between builds.

~~~sh
obj=src/CMakeFiles/libclovervm_objects.dir/runtime/interpreter.cpp.o
ninja -C build-release check_interpreter_abi "$obj"
objdump -d --no-show-raw-insn "build-release/$obj"
objdump -d --no-show-raw-insn build-release/tests/interpreter_abi_probe
~~~
