# Clover C API

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Public native extension API, module initialization, values, errors, and lifetimes |
| Owning layers | Public C API, native modules, runtime values, and managed/native boundaries |
| Validated against | `a9b8b0a` (2026-07-11) |
| Supersedes | N/A |

This document describes clovervm's native extension API.

The API is currently intended for in-tree and VM-version-matched native modules,
not for stable third-party binary compatibility. The boundary is still a C
boundary: extension modules should not depend directly on C++ VM object layout,
`Value`, `ThreadState`, `ModuleObject`, ownership handles, allocator internals,
or pending-exception transport.

The API should be shaped so it can grow into a stable external ABI later.

## Scope

Goals:

- Load native extension modules from dynamic libraries through ordinary imports.
- Keep public library policy in Python modules, with private native modules
  providing narrow primitives.
- Initialize each imported native module instance independently.
- Expose a C API rather than a C++ VM-internals ABI.
- Let native function registration and return values match the VM's natural
  "value or exception marker" convention without exposing `Value` layout.

Non-goals:

- Promise cross-version binary compatibility for third-party extensions.
- Expose C++ VM internals through the extension boundary.
- Support non-ASCII native module names.
- Support arbitrary CPython C API compatibility.
- Provide a full packaging story for external native extensions.

## Frame pointers and native callbacks

On AArch64 and x86-64, native code must preserve a walkable frame-pointer
chain whenever it can remain on the stack during collection or re-entry
into Python. This applies to module initializers, extension functions and
any intervening library that calls back into CloverVM. Build those C and
C++ translation units with `-fno-omit-frame-pointer` when using Clang.
The in-tree build already applies this flag.

Re-entry can be indirect. For example, `clover_dict_set_item` with an
integer key can invoke Python while the module initializer is still active.
A library that returns before any re-entry or collection needs no special
build flags. If a prebuilt library cannot guarantee a walkable chain,
defer VM work until it returns. The [stack walker](native-managed-boundaries.md#frame-links-across-native-re-entry)
cannot currently skip such a library during a callback.

## VM startup configuration

The embedder API in `clovervm/clovervm.h` creates a VM from an explicit
configuration. Initialize the structure before setting optional fields:

```c
clover_vm_config config;
clover_vm_config_init(&config);
config.signal_policy = CLOVER_SIGNALS_INSTALL;
config.argc = script_argc;
config.argv = script_argv;
clover_vm *vm = clover_vm_new(&config);
```

`clover_vm_config_init` defaults to `CLOVER_SIGNALS_LEAVE_UNCHANGED`, preserving
an embedding host's signal disposition. The command-line runner explicitly
selects `CLOVER_SIGNALS_INSTALL` for interactive, command and file execution.
Installation currently ignores SIGPIPE; SIGINT/KeyboardInterrupt and other
signal setup are separate work. Internal C++ VirtualMachine construction has
no signal-policy side effects.

Configuration is borrowed only during creation and is not retained. A null
configuration, invalid signal enum, invalid argument vector, or signal
installation failure returns null before VM construction. Bootstrap and
allocation failure behavior follows the existing VM policy. Signal disposition is process-wide: leaving
it unchanged does not undo another VM's installation, and destroying a VM
does not restore the previous disposition. Initialization is a caller-controlled
process policy decision; creating multiple VMs does not give each a separate
signal policy. Callers must coordinate changes to the host's signal policy.

`argc` and `argv` supply the exact UTF-8 strings to copy into the VM's
`sys.argv`, including element zero. A zero count selects `[""]` and ignores
`argv`. With a positive count, the array and each counted entry must be
non-null, and no trailing null pointer is required. Empty strings are valid.
Validation and decoding happen before applying the signal policy. The caller
can release the array and strings when `clover_vm_new` returns.

The config initializer is an embedder export, not a native-extension export.
The argument fields extend the configuration layout, so binary callers
compiled against the earlier layout need to rebuild.

## Conventions

All `const char *` strings accepted by the native extension API are UTF-8
encoded unless a function explicitly documents a narrower temporary
restriction. Invalid UTF-8 is an API error. Name arguments such as module
constant names and extension function names must be non-null and non-empty.

Most C API functions return `CLOVER_STATUS_OK` for success and
`CLOVER_STATUS_ERROR` for failure:

```c
typedef enum clover_status
{
    CLOVER_STATUS_OK = 0,
    CLOVER_STATUS_ERROR = -1,
} clover_status;
```

`clover_handle` is an opaque value handle. Extension modules must not inspect or
construct it directly; use `clover_*` helpers instead.

## Module Shape

Native extension modules are ordinary import targets. The intended standard
library pattern is:

```text
stdlib/time.py
  public Python module
  imports _time
  defines user-facing policy and compatibility

_time.clover.dylib / _time.clover.so / _time.clover.dll
  private native extension module
  defines OS/VM primitives
```

Example Python wrapper:

```python
from _time import monotonic
from _time import sleep
```

This keeps native dependencies explicit in Python source while keeping most
stdlib behavior visible to the compiler, optimizer, and JIT.

Extension modules use clover-specific dynamic library suffixes:

```text
_time.clover.dylib
_time.clover.so
_time.clover.dll
```

The clover-specific suffix is preferred because these extensions are not
CPython extensions.

## Init Symbols

Native extension modules use a CPython-inspired symbol convention, but without
Unicode/punycode support.

```text
init symbol = clover_module_init_ + module_name_with_dots_replaced_by_underscores
```

Examples:

```text
_time          -> clover_module_init__time
math._fast     -> clover_module_init_math__fast
pkg.native_os  -> clover_module_init_pkg_native_os
```

Native extension module names are ASCII-only for now. The mapping is not
reversible and may collide for names that differ only by dots versus
underscores. Such collisions are unsupported for native extensions.

A single dynamic library may export more than one init symbol. Importing two
module names from the same library still creates two separate module objects and
calls the name-specific init function for each module.

## Module Initialization

The native init function receives an opaque module builder:

```c
typedef struct clover_native_module_builder clover_native_module_builder;
typedef struct clover_context clover_context;

CL_EXPORT clover_status clover_module_init__time(
    clover_context *ctx,
    clover_native_module_builder *builder);
```

The builder is bound to one fresh module object. The VM creates the module and
calls the init function. The init function populates that module through builder
APIs.

The init contract is:

```text
return CLOVER_STATUS_OK on success
return CLOVER_STATUS_ERROR on failure, with an exception set through the builder/API
do not create or return a module object
do not cache Python-visible module-owned objects in process-global C state
store per-module state on or through the module instance
```

This makes native module initialization multi-instance from the beginning. If
user code deletes `sys.modules["_time"]` and imports `_time` again, clovervm
creates a fresh module object and calls the init function again for that
instance.

## Module Values

The builder can add values to the module:

```c
clover_status clover_module_add_value(
    clover_native_module_builder *builder,
    const char *name,
    clover_handle value);
```

`name` is a UTF-8 string. Values are manufactured through the runtime API:

```c
clover_module_add_value(builder, "answer", clover_int_from_int64(ctx, 42));
clover_module_add_value(builder, "greeting",
                        clover_string_from_utf8(ctx, "hello"));
clover_module_add_value(builder, "nothing", clover_none(ctx));
clover_module_add_value(builder, "pair",
                        clover_tuple_from_pair(
                            ctx, clover_int_from_int64(ctx, 1),
                            clover_int_from_int64(ctx, 2)));
```

## Function Registration

Function registration is arity-typed. The API uses one registration function per
supported arity, and each registration function accepts a suitably typed
function pointer.

Fixed arities from 0 through 7 are currently supported:

```c
typedef struct clover_context clover_context;
typedef uintptr_t clover_handle;

typedef clover_handle (*clover_extension_fn_0)(clover_context *ctx);
typedef clover_handle (*clover_extension_fn_1)(clover_context *ctx,
                                              clover_handle arg0);
typedef clover_handle (*clover_extension_fn_2)(clover_context *ctx,
                                              clover_handle arg0,
                                              clover_handle arg1);
/* ... through clover_extension_fn_7 */

clover_status clover_module_add_function_0(
    clover_native_module_builder *builder,
    const char *name,
    clover_extension_fn_0 fn,
    const char *docstring);

clover_status clover_module_add_function_1(
    clover_native_module_builder *builder,
    const char *name,
    clover_extension_fn_1 fn,
    const char *docstring);

/* ... through clover_module_add_function_7 */
```

This avoids passing an arity integer that can disagree with the function pointer
type. C and C++ compilers will reject wrong callback shapes.

Function docstrings are UTF-8 strings; pass `NULL` for no docstring.

## Runtime API

Native function callbacks receive a context and opaque argument handles.
They return a `clover_handle`: a normal value on success, or the context's error
marker after setting a pending exception.

Implemented runtime APIs:

```c
clover_handle clover_propagate_error(clover_context *ctx);
clover_handle clover_none(clover_context *ctx);
clover_handle clover_bool_from_bool(clover_context *ctx, bool value);
clover_handle clover_true(clover_context *ctx);
clover_handle clover_false(clover_context *ctx);
clover_handle clover_int_from_int64(clover_context *ctx, int64_t value);
clover_handle clover_int_from_uint64(clover_context *ctx, uint64_t value);
clover_handle clover_float_from_double(clover_context *ctx, double value);
clover_handle clover_string_from_utf8(clover_context *ctx,
                                     const char *utf8_value);
clover_handle clover_tuple_from_array(clover_context *ctx,
                                     const clover_handle *items,
                                     size_t count);
clover_handle clover_tuple_from_pair(clover_context *ctx,
                                    clover_handle item0,
                                    clover_handle item1);
clover_status clover_float_as_double(clover_context *ctx,
                                     clover_handle value,
                                     double *out);
clover_status clover_int_as_int64(clover_context *ctx,
                                  clover_handle value,
                                  int64_t *out);
clover_status clover_int_as_uint64(clover_context *ctx,
                                   clover_handle value,
                                   uint64_t *out);
clover_status clover_int_as_uint32_mask(clover_context *ctx,
                                       clover_handle value,
                                       uint32_t *out);
clover_handle clover_bytes_from_data(clover_context *ctx,
                                     const uint8_t *data, size_t size);
clover_status clover_byteslike_size(clover_context *ctx,
                                   clover_handle value,
                                   size_t *out);
typedef void (*clover_readonly_bytes_callback)(const uint8_t *data,
                                              size_t size, void *state);
clover_status clover_byteslike_with_readonly_data(
    clover_context *ctx, clover_handle value,
    clover_readonly_bytes_callback callback, void *state);
clover_status clover_is(clover_context *ctx,
                        clover_handle left,
                        clover_handle right,
                        bool *out);
clover_handle clover_raise_overflow_error(clover_context *ctx,
                                         const char *utf8_message);
clover_handle clover_raise_value_error(clover_context *ctx,
                                      const char *utf8_message);
clover_handle clover_raise_os_error(clover_context *ctx, int error_number,
                                   const char *utf8_message,
                                   clover_handle filename,
                                   clover_handle filename2);
```

`clover_raise_os_error` raises the canonical builtin `OSError` subclass selected
by the supplied error number, with the supplied UTF-8 message and original
filename objects. Pass `clover_none(ctx)` for absent filenames. It uses the
native OSError constructor's field and `args` normalization without invoking
Python constructor overrides. Capture `errno` before cleanup or other API calls;
this function never reads the process's current `errno`. Invalid UTF-8 or a null
message raises `ValueError`; invalid value handles follow ordinary API error
propagation. The message is copied during the call and filenames are retained
by the exception. The result is an exception-marker handle.

`clover_bool_from_bool` converts a C `bool` to the Python `True` or `False`
singleton. `clover_true` and `clover_false` return those singletons explicitly.
All three allocate context-scoped handles using the same ownership and lifetime
conventions as `clover_none`. The managed values have exact type `bool` and
preserve Python `is True` / `is False` identity; handle storage addresses need
not match. These factories do not extract booleans from Python values or perform
Python truth testing.

Integer constructors preserve the full signed or unsigned 64-bit range, returning
a tagged small integer when possible and a heap BigInt otherwise.
`clover_float_as_double` reads stored float, int, and bool payloads, including
supported native subclasses. Booleans convert to `0.0` or `1.0`. Heap integers
round to binary64 with ties to even and raise `OverflowError` if the rounded
result would be infinite. Other types raise `TypeError`. The conversion does
not invoke Python conversion hooks. A failure leaves a supplied output slot
set to `0.0`.

`clover_int_as_int64` accepts either representation and raises `OverflowError`
when the value lies outside the signed 64-bit range.
`clover_int_as_uint64` accepts nonnegative integers through `UINT64_MAX` and
raises `OverflowError` for negative values or larger magnitudes.

Conversion helpers set a pending exception on failure and return
`CLOVER_STATUS_ERROR`. Callers propagate that failure by returning
`clover_propagate_error(ctx)`.

`clover_is` compares the underlying managed values for Python `is`
identity. It must not compare handle storage addresses once handles become
indirect.

### Masked integer conversion and read-only byte borrowing

`clover_int_as_uint32_mask` accepts stored builtin int/bool values, including
integer subclasses, and writes their value modulo 2**32. Negative and arbitrary-size
integers do not raise overflow. It calls no Python conversion hooks; custom
`__index__` objects are rejected with `TypeError`. The existing range-checked
integer converters retain their behavior.

`clover_bytes_from_data` copies native storage into an exact bytes object.
The caller owns the storage and must keep it stable through VM allocation.
A null pointer is valid only for zero length. Invalid null input raises
`ValueError` and unrepresentable sizes raise `OverflowError`. On failure
the returned handle carries the exception marker.

`clover_byteslike_size` and `clover_byteslike_with_readonly_data` accept stored
bytes/bytearray payloads, including supported subclasses, without calling Python
length, indexing or conversion hooks. They provide no general buffer protocol.
The size query validates input before other argument conversions when ordering
matters, as for CRC seeds.

The read-only callback runs synchronously exactly once on success, including for
an empty payload, and is never called for invalid arguments. `state` may be null.
No input copy is made. The caller's input handle remains rooted for the call;
the API retains payload lifetime while the callback executes. The pointer is
valid only during the callback. Do not dereference an empty payload.

The callback must not call VM APIs or Python, allocate VM objects, poll safepoints,
mutate or resize the payload through any alias, throw, or retain its pointer.
Native execution must remain exclusive throughout the borrow. Current pointer
stability relies on this no-collection contract, not a pin. Future pinning belongs
inside the API boundary, without requiring changes to callback callers. Save
results in caller-owned native storage and box them only after the API returns.

These APIs return `CLOVER_STATUS_ERROR` with a pending exception on failure.
These APIs reject wrong payload or seed types, sentinel handles, and null
handles. They preserve a pending exception carried by an error marker.
Null output pointers or a null callback raise
`ValueError`. Non-null outputs are initialized
to zero before conversion. Non-null handles must be valid live API handles;
arbitrary integer addresses are not validated.

### Dictionary API

The implemented dictionary C API provides the currently implementable core of
CPython's dictionary surface:

- dict/exact-dict type checks and construction of a fresh exact builtin dict
- clear and copy
- semantic lookup, assignment, deletion, membership, setdefault, and pop
- UTF-8 string-key variants of those operations where CPython provides them
- key, value, and item snapshots
- length and positional key/value iteration

Dictionary construction and length cannot run Python. Key operations may invoke
`__hash__`, equality, descriptors, and arbitrary Python code, and therefore may
set pending exception state. Deletion raises `KeyError` for a missing key.
Lookup, membership, and C API pop report an ordinary miss explicitly without
raising `KeyError`.

Fresh exact builtin dictionaries start in the canonical string-keyed shape.
Arbitrary-key operations promote them in place to the general shape as needed;
UTF-8 string-key operations retain the exact-string fast path when the receiver
shape permits it. The C API does not expose either shape as a separate type.

The signatures are:

```c
clover_status clover_dict_check(
    clover_context *ctx,
    clover_handle value,
    bool *out);
clover_status clover_dict_check_exact(
    clover_context *ctx,
    clover_handle value,
    bool *out);
clover_handle clover_dict_new(clover_context *ctx);

clover_status clover_dict_clear(
    clover_context *ctx,
    clover_handle dict);
clover_handle clover_dict_copy(
    clover_context *ctx,
    clover_handle dict);
clover_status clover_dict_size(
    clover_context *ctx,
    clover_handle dict,
    size_t *out);

clover_status clover_dict_contains(
    clover_context *ctx,
    clover_handle dict,
    clover_handle key,
    bool *out);
clover_status clover_dict_set_item(
    clover_context *ctx,
    clover_handle dict,
    clover_handle key,
    clover_handle value);
clover_status clover_dict_del_item(
    clover_context *ctx,
    clover_handle dict,
    clover_handle key);
clover_status clover_dict_get_item(
    clover_context *ctx,
    clover_handle dict,
    clover_handle key,
    bool *found,
    clover_handle *out_value);
clover_status clover_dict_set_default(
    clover_context *ctx,
    clover_handle dict,
    clover_handle key,
    clover_handle default_value,
    bool *was_present,
    clover_handle *out_value);
clover_status clover_dict_pop(
    clover_context *ctx,
    clover_handle dict,
    clover_handle key,
    bool *found,
    clover_handle *out_value);

clover_status clover_dict_contains_string(
    clover_context *ctx,
    clover_handle dict,
    const char *key,
    bool *out);
clover_status clover_dict_set_item_string(
    clover_context *ctx,
    clover_handle dict,
    const char *key,
    clover_handle value);
clover_status clover_dict_del_item_string(
    clover_context *ctx,
    clover_handle dict,
    const char *key);
clover_status clover_dict_get_item_string(
    clover_context *ctx,
    clover_handle dict,
    const char *key,
    bool *found,
    clover_handle *out_value);
clover_status clover_dict_pop_string(
    clover_context *ctx,
    clover_handle dict,
    const char *key,
    bool *found,
    clover_handle *out_value);

clover_handle clover_dict_keys(
    clover_context *ctx,
    clover_handle dict);
clover_handle clover_dict_values(
    clover_context *ctx,
    clover_handle dict);
clover_handle clover_dict_items(
    clover_context *ctx,
    clover_handle dict);
clover_status clover_dict_next(
    clover_context *ctx,
    clover_handle dict,
    size_t *position,
    bool *found,
    clover_handle *out_key,
    clover_handle *out_value);
```

Lookup uses the modern explicit contract modeled on `PyDict_GetItemRef`, without
copying CPython reference ownership. On a hit, it returns
`CLOVER_STATUS_OK`, sets `found` to true, and stores the value in `out_value`.
On an ordinary miss, it returns `CLOVER_STATUS_OK`, sets `found` to false, and
stores the `None` handle in `out_value`. On failure, it returns
`CLOVER_STATUS_ERROR`, sets `found` to false, stores the `None` handle in
`out_value`, and preserves the pending exception. Both output pointers are
required. The value output is semantically meaningful only on a hit.

The public header includes `<stdbool.h>`, so `bool` is available to C callers
and is already part of the API through `clover_is`.

`set_default` uses the same status-plus-output style, reports whether the key was
already present, and returns the resulting value. On error it sets
`was_present` to false and stores the `None` handle in `out_value`. C API pop
reports found/missing and optionally returns the removed value; on a miss or
error, a non-null `out_value` receives the `None` handle. Unlike Python
`dict.pop()` without a default, an ordinary C API pop miss does not raise
`KeyError`. These choices follow the modern CPython `PyDict_SetDefaultRef` and
`PyDict_Pop` contracts.

The snapshot functions return new list objects, matching CPython's dictionary C
API rather than Python-level dict views. `clover_dict_next` treats `position` as
opaque and starts when the caller initializes it to zero. `found` is required;
`out_key` and `out_value` may be null when the caller does not need that output.
At end of iteration it sets `found` to false and stores `None` in each non-null
handle output. The set of dictionary keys must not change during positional
iteration.

Clover does not initially expose CPython's legacy lookup variants that silently
suppress hash/equality exceptions or use a null result plus pending-exception
inspection to distinguish missing from failure.

Returned value handles have the same context-managed lifetime as other runtime
API handles. The implementation delegates to the semantic C++ `Dict` interface,
so shape promotion, reentrant-equality defense, canonical hash handling, and
pending-exception behavior are shared with Python-visible dictionaries. Raw
`string_keyed_*` storage helpers are not exposed through the C API.

The first slice deliberately omits mapping merge/update, mapping proxies,
watchers, view-type checks, `OrderedDict`, unchecked-size macros, and legacy
lookup variants. The CPython API remains the naming and behavioral reference
when an omitted surface becomes implementable and is justified by a concrete
native-module need.

Explicit semantic errors use a raise helper directly. Raise helpers set the
pending exception and return the same error marker.

Example:

```c
static clover_handle sleep_fn(clover_context *ctx, clover_handle secs)
{
    double seconds;
    if(clover_float_as_double(ctx, secs, &seconds) != CLOVER_STATUS_OK)
    {
        return clover_propagate_error(ctx);
    }

    if(seconds < 0.0)
    {
        return clover_raise_value_error(
            ctx, "sleep length must be non-negative");
    }

    sleep_seconds(seconds);
    return clover_none(ctx);
}
```

## Error Handling

Failure from a native callback or init function must correspond to pending
exception state in the VM. Native code should set pending exception state
through builder or runtime APIs, not by touching VM internals.

For callbacks:

```text
return a normal clover_handle on success
return clover_propagate_error(ctx) after a helper has set a pending exception
return a raise-helper result for explicit semantic errors
```

Callbacks are trusted to preserve this pairing. In particular, a callback must
not ignore a failing helper and then return a normal handle while an exception
is pending. The VM does not validate that case on every callback return; doing
so violates the extension contract and may leave the VM in an inconsistent
state.

For init functions:

```text
return CLOVER_STATUS_OK on success
return CLOVER_STATUS_ERROR after a builder/API helper has set a pending exception
```

## State And Lifetime

Native modules should be instance-oriented.

Do:

```text
store Python-visible state on the module instance
write native functions that receive all needed Python-visible state through args
```

Do not:

```text
store module-owned Clover objects in process-global C/C++ variables
assume init runs only once per process
assume sys.modules permanently owns the first module object
```

If native modules need private C state, add an explicit module-state facility to
the builder. That state should be owned by the module instance and finalized
with it, rather than hidden behind C globals.

## In-Tree Build Integration

The build system provides a helper for in-tree native modules:

```cmake
clovervm_add_native_module(_time
    SOURCES
        native_modules/time_module.c)
```

The helper:

```text
builds a dynamic library/module target
names the output with a clover extension suffix
compiles against the public Clover C API headers
avoids linking in a second copy of the VM
places the output somewhere import search can find it
applies the same warning and sanitizer policy as the rest of the project
```

Executable targets that load native modules must export the extension API
symbols needed by native modules or link through a shared VM support library.

## Intrinsics Versus Extensions

The current VM has an internal C++ native-function mechanism used for builtins
and implementation code. It can use overloaded C++ helpers and direct `Value`
return conventions because it is compiled as part of the VM.

The C API described here is a different boundary:

```text
intrinsic functions:
  C++ implementation convenience
  direct Value and ThreadState access
  no dynamic library boundary

extension functions:
  opaque handles
  module builder
  arity-typed C function registration
  extension callbacks return clover_handle or clover_propagate_error(ctx)
  dynamic library boundary
```

The extension implementation may internally wrap C callbacks in the existing
managed `Function`/native-thunk representation, but that should remain an
implementation detail.
