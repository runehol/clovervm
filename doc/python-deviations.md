# Known Python Semantic Deviations

This document tracks intentional or temporary deviations from CPython/Python
semantics. The goal is to make each gap explicit enough that we can accept it
for a slice without forgetting to revisit it later.

This is not a list of unsupported Python features. Add entries here when
clovervm implements a construct or runtime surface, but the behavior differs
from Python.

## Context Managers

### `with` statement `__exit__` lookup timing

Python evaluates and preserves the context manager exit function before calling
`__enter__`. In specification form, it is roughly:

```python
manager = EXPR
exit = type(manager).__exit__
value = type(manager).__enter__(manager)
```

The current clovervm `with` implementation calls `__exit__` later through
`CallSpecialMethod` on the manager. That means mutations between `__enter__` and
block exit may affect which `__exit__` implementation runs.

To close: make the `with` lowering load and preserve the exit target before
calling `__enter__`. See [#187](https://github.com/runehol/clovervm/issues/187).

### Traceback argument to `__exit__`

Python passes `(exc_type, exc_value, traceback)` to `__exit__` on exceptional
exit. clovervm currently has exception objects but not full traceback objects.

The current implementation passes:

```python
(exc_value.__class__, exc_value, None)
```

Reason: this preserves the most important suppression behavior while tracebacks
are not represented.

To close: add traceback objects and thread them through exception propagation.

## Class Construction

### Class-body `__class__` shadowing is unsupported

CPython permits a class-body binding such as `__class__ = object` as a
namespace entry. CloverVM explicitly rejects a surviving `__class__` binding
when building the class, with `TypeError: __class__ shadowing in class bodies is
not supported`.

Reason: the current shape-backed attribute model does not support independently
shadowing its synthetic `__class__` descriptor. Ordinary instance `__class__`
reassignment retains its existing behavior.

### Class calls only partially support custom `__new__`

Python class construction calls `__new__` first, then conditionally calls
`__init__` on the returned object. clovervm's class-call path currently builds a
constructor thunk from either the ordinary allocate-then-`__init__` path or a
`__new__`-only path.

If a class supplies `__new__` and no `__init__`, clovervm calls `__new__` with
the class argument and preserves normal argument adaptation. If a class supplies
both custom `__new__` and `__init__`, clovervm still does not implement Python's
full constructor protocol.

Reason: the current constructor thunks cover the common allocate-then-init path
and the new-only path separately. They do not yet represent the more general
`__new__`/`__init__` interaction where `__init__` is called only when Python
would call it for the object returned by `__new__`.

To close: teach class calls to handle the combined custom `__new__` plus
`__init__` protocol, including non-instance returns and conditional `__init__`
dispatch.

### `dict` construction is implemented by `__new__` only

CPython's `dict.__new__` allocates an empty dictionary and `dict.__init__`
populates it. CloverVM's exact builtin `dict` instead installs a private
Python-backed `__new__` that accepts mapping, iterable-of-pairs, and keyword
inputs and returns the populated dictionary. It does not install
`dict.__init__`.

Consequently, direct calls to `dict.__new__` return populated dictionaries and
direct reinitialization through `dict.__init__` is unavailable. Ordinary
`dict(...)` construction preserves positional-input-before-keyword ordering.

Reason: CloverVM's constructor thunks support new-only construction directly,
while the combined `__new__`/`__init__` protocol remains incomplete.

To close: implement the full combined constructor protocol, then restore the
CPython allocation/population split.

### Bytes iteration

`bytes.__iter__` returns a dedicated `bytes_iterator` yielding unsigned integer
values from the stored byte payload, including for inherited bytes subclasses.
Subclass `__iter__` overrides still apply to ordinary iteration. Exhaustion is
permanent and releases the retained source on the first exhausted advance.
Iterator length hints and pickling/state methods remain unsupported, following
the bounded native iterator interface. General sequence-only `__getitem__`
iteration fallback remains unsupported.

### `bytes.join` uses stored byte payloads and the existing iterator subset

`bytes.join(iterable, /)` accepts stored bytes (including bytes subclasses) and
bytearray elements, returning exact bytes. It fully consumes nonexact-sequence
inputs before validating elements or observing their byte payloads. Later source
callbacks can therefore mutate earlier bytearrays before they are copied, and
iterator exceptions take precedence over invalid-element errors. Stored payloads
bypass conversion, length, and indexing hooks. A singleton exact bytes element
is returned unchanged; other singleton elements are copied into exact bytes.

General buffers and `bytearray.join` remain unsupported. Like the existing
iterable materializers, this method has no sequence-only fallback or length-hint
callbacks; CPython can instead raise from a length hint before consuming items.
Empty-result interning is unspecified. Checked result lengths use the VM's SMI
storage limit, and heap exhaustion retains the existing fatal VM heap policy.

### `str.join` uses stored strings and the existing iterator subset

`str.join(iterable, /)` accepts stored strings, including subclasses, and
returns exact str. Exact list/tuple inputs use their native contents; subclasses
and other supported iterables are fully consumed before element validation.
Iteration errors therefore take precedence over invalid-element errors. Stored
payloads bypass conversion, length, and indexing hooks. A singleton exact str
is returned unchanged; a singleton subclass is copied into exact str.

As with `bytes.join`, sequence-only fallback and length-hint callbacks remain
unsupported. Iterator-return validation retains the existing runtime limitation:
a custom `__iter__` returning a list can be consumed instead of being rejected
as CPython requires. This slice does not change generic iterator acquisition.
Empty-result interning is unspecified. Both methods share native
checked sizing, ownership and copying: lengths are bounded by SMI storage and
allocation-byte arithmetic, and payload views are reacquired after allocation.
Heap exhaustion retains the existing fatal VM heap policy. Bytes iteration is
not introduced by this method; acceptance follows existing iterator support.

### `bytearray` provides a bounded mutable byte container

`bytearray` supports empty/zero-filled construction, stored bytes/bytearray
copies, integer iterables, length/truth, indexing and slicing, item/slice
assignment and deletion, `append`, `extend`, `clear`, `pop`, `insert`, `remove`,
`reverse`, `copy`, `find`, `rfind`, `index`, `rindex`, `count`, `startswith`,
`endswith`, `split`, `rsplit`, `partition`, `rpartition`, `splitlines`,
`expandtabs`, repr/str, all six
comparisons with bytes/bytearray, and live integer iteration. `bytes(bytearray)` copies into
an independent immutable bytes object; bytes immutability and hashing are unchanged.

Like the existing dict boundary, construction is implemented by a Python-backed
`__new__` that returns a populated object. Direct `__new__` therefore differs
from CPython, `__init__`/reinitialization is unavailable, and bytearray subclassing
is rejected. Encoded-string constructors, arbitrary buffer objects, general
user-defined `__index__`, concatenation/repetition and other bytes-like
methods remain deferred. Iterable conversion uses the existing iterator subset:
there is no sequence-only fallback or length-hint callback. Stored integer/bool
payloads (including supported integer subclasses) are accepted. Counts and
growth are checked against the VM's SMI storage limit; heap exhaustion retains
the existing fatal VM heap policy rather than recoverable `MemoryError`.

`pop(index=-1, /)` and `insert(index, item, /)` validate stored integer indices
against signed 64-bit platform bounds before empty/bounds checks or byte
validation; overflowing indices raise `OverflowError`. Insertion clips valid
indices to the ends. `remove(value, /)` validates a byte and removes its first
occurrence without equality callbacks. Integer-subclass overrides are bypassed;
general `__index__` objects are rejected without callbacks. `reverse()` mutates
in place and `copy()` returns an independent exact bytearray, including for empty
inputs. Mutators retain the existing live-iterator cursor behavior and permanent
exhaustion. Native argument/receiver diagnostics may differ in wording.

Search methods accept stored bytes/bytes-subclass and bytearray payloads;
`find`, `rfind`, `index`, `rindex`, and `count` also accept stored integer/bool
byte needles in `0..255`. `startswith` and `endswith` accept tuples of these
binary payloads, trying entries in order until a match; an invalid entry raises
only when reached. Stored tuple, bytes, and integer subclass hooks are bypassed.
All seven methods are positional-only, validate start then end before needles,
and accept `None` and arbitrarily large stored integer bounds with clipping.
Starts beyond the end and reversed ranges remain no-match ranges, including
for empty needles. Counts are non-overlapping. Custom `__index__` and general
buffer inputs remain unsupported without callbacks; native diagnostic wording
may differ. Search retains owners and borrows spans only during synchronous
scans without allocation, callbacks, safepoints, or mutation.
Run `python3 tests/host/test_bytearray_search.py [path/to/clovervm]` with
CPython 3.14.5 for the reproducible native-method differential trace.

Splitting and partitioning follow CPython 3.14.10 for supported inputs.
`split(sep=None, maxsplit=-1)` and `rsplit` accept keyword arguments, use
ASCII whitespace for `None`, and convert `maxsplit` before validating the
separator. Signed platform-size integer/bool limits are supported; negative
limits mean unlimited splitting and overflow raises `OverflowError`.
`partition(sep, /)` and `rpartition` require a positional separator. Explicit
separators accept stored bytes/bytes-subclass and bytearray payloads; empty
separators raise `ValueError`, even with a zero split limit. Every result
component is a fresh exact bytearray, including empty pieces, no-match copies,
and matched partition separators. Source/separator aliases are supported.
Custom `__index__`, general buffers and bytearray subclasses retain the existing
unsupported boundary; native error wording may differ. The offset scan is
shared with bytes; result construction preserves each type's identity rules.
For explicit separators longer than 16 bytes, these four methods on both types
use constant-space Two-Way search in either direction. Separator factorization
is reused across split ranges, giving linear total scanning/preprocessing time
in source plus separator length. Shorter separators retain a bounded library
search path. Search state and payload views expire before result allocation.
The adapted factorization's source and license attribution are recorded in
`src/builtin_types/separator_search.h`.
Run `python3.14 tests/host/test_bytearray_split.py [path/to/clovervm]` using
CPython 3.14.10 for the supported-input differential trace.

The same `SeparatorSearch<CharT>` matcher serves explicit-separator `str.split`,
`rsplit`, `partition`, and `rpartition`, using full-width unsigned character
comparisons and a separately measured eight-character library-search cutoff.
String validation, whitespace splitting, and result identity policies are
unchanged. Explicit-separator scans retain their owners and finish before
result allocation; only offsets survive the scan. Other string search methods
are outside this change.
Run `python3.14 tests/host/test_string_separator_search.py [path/to/clovervm]`
using CPython 3.14.10 for the string search oracle.

Item access, assignment, and deletion enter native code, with trusted handlers
for SMI and slice keys. Slice assignment inspects the replacement on every
cached call: bytes and distinct bytearrays copy directly into the destination,
reusing spare capacity; self-assignment snapshots before modifying storage.
Only the iterable fallback enters the managed snapshot loop.

`extend` copies stored bytes/bytearray payloads directly, reusing spare capacity
and handling self-extension without a snapshot. Arbitrary iterable extension
and iterable slice assignment validate a private snapshot before committing;
mutations performed by input callbacks remain visible on failure.
Slices are validated before input consumption and normalized against the current
length after callbacks. Iterators follow current contents through backing
replacement, release their source on exhaustion, and remain exhausted after
later mutations of that source.

The internal `with_bytearray_writable_bytes` API permits only a synchronous,
exclusive native operation without allocation, callbacks, safepoints,
reclamation, resizing, alias mutation or retained pointers. It preserves owner
lifetime, not pinning. This is not a buffer protocol, memoryview, or persistent
export. FileIO `readinto` integration is separate; concurrent/moving collection,
Python signal callbacks and asynchronous I/O must reassess this contract.

### Binary stripping accepts stored binary charsets

`bytes` and `bytearray` provide positional-only `strip(bytes=None, /)`,
`lstrip`, and `rstrip`, checked against CPython 3.14.10. Omitted or `None`
charsets remove only ASCII whitespace (`0x09..0x0d` and `0x20`). Explicit
stored bytes/bytes-subclass or bytearray payloads are sets of removable bytes,
including NUL and high-bit bytes; an empty charset removes nothing. Invalid
charsets raise `TypeError` even for empty receivers. Subclass conversion,
length, indexing, and iteration hooks are bypassed. General buffer inputs and
bytearray subclass construction remain unsupported; native diagnostic wording
may differ from CPython.

Unchanged exact bytes return the receiver; bytes-subclass results are exact
bytes. Every bytearray result is an independent exact bytearray, including
unchanged and empty results. Source/charset aliases are supported. Explicit
binary charset membership uses a fixed 256-entry stack table; the complete
operation takes linear time in source plus charset length and constant extra
scan space. The shared `scan_strip<CharT>` boundary scanner also serves strings,
whose whitespace classification, charset lookup, call behavior, and result
construction remain unchanged. The synchronous scans cannot allocate, call
Python, mutate payloads, or poll safepoints. Binary result allocation retains
only offsets; owned source payloads are reacquired for copying afterward.

Run `python3.14 tests/host/test_binary_strip.py [path/to/clovervm]` with
CPython 3.14.10 for the supported-input differential trace. Interpreter
regressions also cover all 256 bytes, aliasing, result identity/independence,
stored-subclass hook bypass, string scanner behavior, and every-safepoint
reclamation. No object-layout, protocol, cache, or core execution changes are
involved.

### Bytes splitting accepts stored binary payloads and integer limits

`bytes.split` and `bytes.rsplit` implement separator/default-None splitting,
ASCII whitespace and signed platform-size `maxsplit` limits, checked against
CPython 3.14.5. `sep` and `maxsplit` accept keywords. `partition` and
`rpartition` accept a positional-only separator and return three-tuples.
A successful partition preserves the separator object (including bytearray);
a failed partition preserves the original receiver, including bytes subclasses.
Split pieces and newly constructed partition pieces are exact bytes.

Separators accept stored bytes/bytes-subclass payloads and bytearray, bypassing
subclass conversion, length, indexing and search hooks. General buffer inputs
remain unsupported. Limits accept stored int/bool/int-subclass payloads without
custom `__index__` callbacks. Out-of-platform-range integers raise OverflowError;
native argument error wording can differ from CPython. Bytearray subclassing
remains unavailable. No changes to interpreter, codegen, JIT, layout, cache or
buffer protocols are involved.

### Binary ASCII case conversion

`bytes` and `bytearray` provide zero-argument `lower`, `upper`, `swapcase`,
`capitalize`, and `title`, referenced to CPython 3.14.10. Only ASCII letters
change; all other bytes are preserved and reset the word boundary for `title`.
`capitalize` uppercases byte zero only and lowercases subsequent ASCII letters.
Results use the base type and bypass stored-payload subclass conversion,
length, indexing, and iteration hooks. Nonempty bytes results are independent
copies even when unchanged; exact empty bytes may reuse their receiver.
Bytearray results are always independent, including empty and unchanged inputs.
Bytearray subclass construction remains unsupported. Native argument-error
wording follows the existing VM conventions. String casing is unchanged.

### String padding uses stored integers and bounded native storage

`str.ljust(width, fillchar=' ', /)`, `rjust` and `center` with the same
signature, and `str.zfill(width, /)` follow CPython 3.14.10 for code-point
padding, default spaces, single-character fill validation, center parity and
ASCII sign handling. Width conversion precedes fill validation, even when no
padding is required. Exact-string no-ops preserve identity; subclass inputs
produce exact strings, using stored payloads without subclass hooks.

Widths accept stored int/bool/int-subclass payloads within the signed platform
index range. Custom `__index__` remains unsupported and raises TypeError without
callbacks. Positive result lengths beyond SMI string-length storage or checked
allocation-size bounds raise OverflowError. Actual heap exhaustion retains the
existing fatal allocator policy rather than promising recoverable MemoryError.
Native argument diagnostics can differ from CPython. Padding counts the existing
string representation's code points, not display columns or grapheme clusters.
No general Unicode framework, layout, protocol or interpreter changes are added.
Run `python3.14 tests/host/test_string_padding.py [path/to/clovervm]` with
CPython 3.14.10 for the differential trace; VM-only storage/index limits have
separate regressions.

`bytes` and `bytearray` also provide `ljust(width, fillchar=b' ', /)`,
`rjust`, `center`, and `zfill(width, /)`, checked against CPython 3.14.10.
All three types share native sizing, center-parity, copying and ASCII-sign
handling templates, with validation, allocation and result policy in each
owning wrapper. Binary fills must be stored bytes (including subclasses) or
bytearray payloads of exactly one byte. Explicit `None` is invalid; omitted
fill uses a space. Width conversion precedes fill validation, which precedes
no-padding shortcuts and positive result-storage limits.

Exact bytes preserve identity when no padding is required; bytes subclasses
produce exact bytes. Bytearray results are always independent exact bytearrays,
including empty and no-padding results and when fill aliases the source.
Subclass length/index/conversion hooks are bypassed for stored payloads and
stored integer widths. The same platform-index and SMI/storage limits apply;
heap exhaustion retains the VM's fatal policy. Custom `__index__`, general
buffers/memoryview and bytearray subclassing remain excluded. Binary padding
preserves every byte value; zfill recognizes only ASCII plus and minus.
Run `python3.14 tests/host/test_binary_padding.py [path/to/clovervm]` for the
binary differential trace. Independent interpreter fixtures include repeated
cached calls, subclass overrides, aliases and every-safepoint reclamation.

## Methods And Attribute Access

### Intrinsic functions share the Python function descriptor

Python-defined and intrinsic functions use CloverVM's `function` type and bind
through the same `__get__`. Their bound methods share the `method` type exposed
as `types.MethodType`. CPython uses separate types for C functions and methods.
CloverVM's method repr uses the function's code name and the receiver's repr.
Bound methods compare their callables for equality and their receivers by
identity. Bound methods are unhashable in CloverVM.

### `staticmethod` and `classmethod` support explicit wrapping and attribute lookup

Both explicit wrapping and decorator syntax are supported. Static methods
return the wrapped value unchanged. Class methods bind the lookup class,
including a subclass that inherits the descriptor. Direct method calls run
the selected descriptor before evaluating arguments. Static method wrappers
also forward direct calls to their wrapped value. Subclassing either wrapper
and metadata forwarding remain deferred.

### Descriptor protocol execution is partial

Attribute bytecodes and the attribute built-ins execute `__get__`, `__set__`,
and `__delete__` hooks, including supported callable-instance hooks through
generic dispatch. Class creation still rejects values that require
`__set_name__` notification. See [descriptor execution](descriptor-execution.md).

Internal native reads and method calls can still reach an unchecked loader
when a Python subclass supplies a descriptor override. The
[open native boundary](descriptor-execution.md#open-attribute-access-initiated-by-native-code)
covers those callers.

## Truthiness

### Length-result index coercion and sys.maxsize

Explicit conversions, Python `not`, and conditional jumps now dispatch
`__bool__`, then `__len__`, using cached special-method lookup and Python return
continuations. Conditional jumps preserve operand identity for short-circuit
expressions. See [Truthiness Dispatch](truthiness-dispatch.md).

Length results accept bool, SMI, and heap integers through INT64_MAX. Non-integer
results with `__index__` remain unsupported and raise TypeError. The native limit
is independent of the current SMI-sized `sys.maxsize`, whose correction is
separate work. Index coercion needs a separate return-validation stage.

### NotImplemented retains its older boolean behavior

Immediate `NotImplemented` deliberately remains truthy, preserving older Python
behavior. Returning it from `__bool__` raises TypeError. The immediate fast path
keeps this behavior intentionally; it is not a pending protocol implementation.

## Builtins And Iteration

### `range()` returns a range iterator

Python's `range()` returns an immutable reusable range object. `iter(range(...))`
then creates a separate range iterator.

clovervm's public `range()` builtin currently returns `RangeIterator` directly.
This works for the current loop and `next(range(...))` slice, but it means the
result is itself a mutable, consumable iterator rather than a reusable range
object.

Reason: the first range slice optimized direct `range(...)` iteration before
adding a distinct Python-visible range object.

To close: introduce a range object, make `range()` return it, and have
`range.__iter__` create a fresh `RangeIterator`.

### `enumerate` and `zip` use the existing iterator protocol subset

`enumerate(iterable, start=0)` and `zip(*iterables, strict=False)` are lazy
native builtin iterator objects with managed construction and stepping methods.
Both accept builtin containers and supported custom iterators, return themselves
from `iter`, and yield exact tuples. Sources are acquired eagerly at construction;
elements are fetched only by `next`. `enumerate` accepts arbitrary-size builtin
integers, bools and integer subclasses for `start`, normalizing the counter to an
exact integer without invoking subclass overrides. Custom `__index__` inputs
remain unsupported. Exact `enumerate(...)` calls use CPython's vectorcall
keyword matching by string payload; inherited and direct `__new__` calls use
dictionary lookup and duplicate-argument validation. All three paths receive
exact string names from [expanded keyword preparation](function-call-adaptation.md#keyword-construction).
The exact-type entry uses the normal constructor-thunk cache, while the public
`__new__` method remains independently callable.

`zip` consumes sources left to right, supports zero inputs and strict length
checking, and preserves CPython 3.14.5 mismatch consumption and diagnostics.
Neither wrapper adds an exhaustion latch: source exceptions and strict mismatches
leave it resumable, and exhaustion remains permanent when its sources remain
exhausted. Non-strict zip and enumerate propagate source `StopIteration` payloads;
strict zip discards them. Reentry uses frame-local partial rows and enumerate
reads its shared counter after the source callback returns.

Construction relies on the existing `iter` implementation. Validation of invalid
`__iter__` results and sequence-only `__getitem__` fallback belong to the separate
ordinary-iteration work. Subclasses preserve their runtime class and inherit the
existing class-call limitations on custom initialization. Pickling, CPython's
private result-tuple recycling/retention behavior, and specialized iteration/JIT
paths are omitted. Held result tuples remain distinct and retain their elements.

### Cycle uses a managed lazy cache

`itertools.cycle(iterable, /)` acquires its source at construction without
advancing it. Successful source results are saved by reference; mutable elements
remain shared. Ordinary source exceptions propagate without closing the source.
The first `StopIteration` discards its payload, releases the source, and switches
permanently to replay, including for resumable inputs. Empty inputs remain
exhausted. Cached elements remain retained until the cycle is released.
Reentry follows CPython 3.14.10's state transitions: a successful outer call still
caches its item after nested exhaustion. Explicit reinitialization is a no-op,
including invalid arguments. When both a nested and an outer source advancement
exhaust, CPython 3.14.10 resets replay to the first saved element for the outer
call. CPython 3.14.4 instead preserves the nested replay position. The cycle
regression and host differential target 3.14.10; the host harness requires that
exact reference version.

Infinite inputs are never eagerly materialized, but their saved-element cache
grows without bound. Inputs use existing iteration support. Allocation-failure
and exact refcount-sensitive finalization timing, subclass fidelity, signature
metadata, copy, pickle, and repr fidelity are excluded. Managed argument-error
wording differs; no native layout or iterator protocol changes are included.

### Groupby shares a managed source with its child iterators

`itertools.groupby(iterable, key=None)` acquires the source at construction and
pulls items on demand. A parent advance invalidates the current group and skips
its unread items. A boundary item and its key stay buffered for the next group.
Key errors consume the item. Equality and truth-testing errors preserve the
candidate, so a retry compares it again. Exhaustion of the source raises
`StopIteration` without its payload and permits a later advance to retry the
source, matching CPython 3.14.10.

Reentrant advancement of the same grouping from a source, key, or equality
callback raises `RuntimeError`. Separate groupings can be nested over child
iterators. Construction uses the existing iterator and call protocols, including
the current limits on iterable validation and sequence-only fallback.
Explicit reinitialization with valid arguments leaves the iterator state intact.
Argument-error wording, subclass and private child type fidelity, exact
finalization timing, repr, copy, and pickle remain outside this slice.

### Combinatorial itertools use managed snapshots and index state

`itertools.combinations`, `combinations_with_replacement`, and `permutations`
snapshot supported input iterables into exact tuples at construction and yield
independent tuple results lazily in lexicographic input-index order. Equal input
elements occupy distinct positions. Pools remain retained after exhaustion;
source iterators are not retained separately from their yielded elements.
Subsequent explicit `__init__` calls are no-ops, including invalid arguments.

Combinations accept builtin int/bool/subclass `r` through the existing
`operator.index` subset; custom non-int `__index__` remains unsupported.
Permutations accepts only builtin int/bool/subclass payloads or `None`, matching
the reference's rejection of custom non-int indices. Both combinations APIs
convert and check signed 64-bit `r` before acquiring the input, then reject
negative values after snapshotting. Permutations snapshots before validating
`r`, with omitted/`None` using the pool length. All APIs consume the input for
`r=0` and yield one empty tuple.

The CPython 3.14.10 checked index-array bound (`r > (2**63 - 1) // 8`) raises
`MemoryError` after acquisition. Already-empty results skip unnecessary index or
cycle allocation. Exact allocation-failure timing, native throughput, tuple
recycling, refcount-sensitive finalization timing, copy/pickle/repr and subclass
or signature metadata fidelity are excluded. Ordinary managed argument-error
wording differs. Inputs use the existing iterator subset, without sequence-only
fallback or length-hint callbacks. No native or general protocol machinery is
added.

## Numeric Semantics

### Negative integer powers preserve exact exponent parity

For integer operands and a negative exponent, power without a modulus returns
a float. CloverVM computes the magnitude using binary64 conversions and takes
the result sign from the original integer exponent. CPython 3.14.10 and 3.15.2
determine parity after conversion to binary64, which can round a large odd
integer to an even value.

For example, `(-1) ** (-(2**60 + 1))` returns `-1.0` in CloverVM and `1.0` in
CPython. With base `-2`, the same exponent returns `-0.0` in CloverVM and
`0.0` in CPython. Integer conversion can still raise `OverflowError`, even
for bases `0`, `1`, and `-1`.

### Reflected arithmetic priority uses the method's defining class

CloverVM gives an arithmetic reflected hook priority when it finds the hook
in the right subtype's MRO before reaching the left operand's class. It binds
the hook when it tries the call. In CPython 3.14.10, when both operands use the
same generic Python arithmetic slot, CPython reads the reflected attribute on
the right class and, if present, on the left class. These class reads can bind
descriptors. If both values are present, CPython uses rich inequality and truth
conversion to decide whether to give the right hook priority. The selected
hook is then looked up on the instance for the call.

CloverVM follows the same defining-class approach as PyPy for the cases
below. Both examples were verified on PyPy 8.0.1 (Python 3.11.17).
See [issue #188](https://github.com/runehol/clovervm/issues/188),
[CPython's generic arithmetic slot](https://github.com/python/cpython/blob/v3.14.10/Objects/typeobject.c#L9314-L9383),
and [PyPy's binary operator dispatch](https://github.com/pypy/pypy/blob/py3.11/pypy/objspace/descroperation.py#L593-L626).

An inherited descriptor can return different values on class access. Here the
class reads yield `B` and `A`, which gives the right hook priority in CPython.

```python
def reflected(other):
    return "right"

class Hook:
    def __get__(self, obj, owner):
        if obj is None:
            return owner
        return reflected

class A:
    __radd__ = Hook()

    def __add__(self, other):
        return "left"

class B(A):
    pass

print(A() + B())  # CPython: right. CloverVM and PyPy: left.
```

An explicit alias creates a class entry on `B`. The class reads in CPython
return the same function, so the left hook gets priority there.

```python
class A:
    def __add__(self, other):
        return "left"

    def __radd__(self, other):
        return "right"

class B(A):
    __radd__ = A.__radd__

print(A() + B())  # CPython: left. CloverVM and PyPy: right.
```

### `math.log` and `math.isnan` use builtin numeric payloads

`math.log` supports builtin ints/bools and int subclasses, including positive
integers too large for binary64. It reads the builtin integer payload through
`int.__int__`, ignoring subclass conversion and arithmetic overrides. The
overflow fallback uses existing correctly rounded integer true division to
normalize a mantissa before calling native libm; it allocates a power-of-two
denominator proportional to the input size. Numerical accuracy assumes binary64
round-to-nearest and platform libm accuracy; results are not guaranteed to be
correctly rounded or bit-identical to CPython.

`math.isnan` uses the existing builtin float/int/bool conversion helper before
comparing the converted float. Nonnumeric values raise `TypeError`, and integers
outside binary64 range raise `OverflowError`, including negative huge integers
encountered during `statistics.geometric_mean` validation. Numeric subclasses
use stored payloads; custom `__float__`/`__index__` protocols remain unsupported.
In particular, CPython calls an int subclass's `__float__` in `isnan` but ignores
that hook in `log`. CloverVM does not reproduce the `isnan` hook behavior.

Existing wrapper call conventions remain: `log` and `isnan` accept keywords,
and an explicit `log(x, None)` uses the natural logarithm. CPython rejects these
forms. Other math functions, including `log2`/`log10` conversion and broader
`isfinite`/`isclose` coercion behavior, are outside this repair. This supplies
math prerequisites for the builtin numeric subset used by
`statistics.geometric_mean`.

### Float NaNs use a canonical hash

All builtin float NaNs hash to `0x02e3779b97f4a7c1`, regardless of sign, payload,
or object address. This avoids common small-integer, boolean, zero, and infinity
hashes and keeps hashes stable across relocation without extra object
storage. Float subclasses inherit this behavior unless they override `__hash__`.
Distinct NaN objects remain distinct dictionary keys; lookup checks identity
before numeric equality. Tuples containing NaNs inherit the hash collisions.

Modern CPython instead uses an object-identity hash for NaNs. CloverVM accepts
collisions, including potentially quadratic insertion for many distinct NaN
keys, in exchange for the simpler relocation-safe policy.

### Base-conversion builtins accept stored integer payloads only

`bin(number, /)`, `oct(number, /)`, and `hex(number, /)` support tagged integers,
arbitrary-size heap integers, booleans, and int subclasses. They format the
stored payload without invoking subclass conversion or arithmetic overrides,
with lowercase prefixes and a leading minus sign for negative values.

Non-int objects with custom `__index__` remain unsupported: these builtins raise
`TypeError` without invoking the hook. CPython 3.14.5 accepts such objects via
its general index protocol. Closing this gap requires separate protocol work;
these builtins do not add a local special-method lookup substitute. Argument
count and keyword errors use the existing native-call binder, so their wording
can differ from CPython. Formatting mini-language support and `int.__format__`
are outside this slice.

### Numeric rounding accepts stored integer precision

The native `int.__round__` and `float.__round__` accept stored integer precision,
including bool and int subclasses. A non-int precision object with a custom
`__index__` raises `TypeError` without calling the hook. CPython 3.14.10 accepts
such objects through the general index protocol. User-defined `__round__`
methods still receive any non-`None` precision passed to the builtin.

### Some integer consumers still require SMI-sized tagged integers

In Python, `bool` is a subclass of `int`, and arbitrary-precision integers are
accepted by APIs that use the integer protocol as long as the value is in range
for the operation. clovervm now models `bool` as an `int` subclass and supports
heap `BigInt` values for general integer arithmetic, but some runtime consumers
still require SMI-sized tagged integer arguments.

For example, Python accepts `range(False)` as `range(0)`, while clovervm reports
`TypeError: range() arguments must be integers`. Non-SMI `BigInt` range
arguments are also outside the current range slice.

Reason: those consumers are still implemented directly on tagged SMI values.
`range()` also currently returns a `RangeIterator` whose fields are SMI-backed.

To close: route SMI-sized argument conversion through the same intlike policy
used by numeric operations where appropriate, and decide per API whether
non-SMI `BigInt` values should be accepted, rejected with Python-compatible
overflow behavior, or require a wider backing representation.

### Integer to bytes conversion

`int.to_bytes(self, /, length=1, byteorder='big', *, signed=False)` reads
stored int, bool and int-subclass payloads for the receiver and length.
Length objects that require custom `__index__` raise `TypeError`. Byte order
uses stored string content. Signedness uses ordinary VM truth testing, with
the VM's existing truth-conversion limits. The managed binder and native
argument checks can use different error wording from CPython 3.14.10.

Signed index-sized length conversion and byte-order type validation precede
the signedness callback.
Byte-order content, nonnegative length and bytes storage limits are checked
after the callback. The VM raises `OverflowError` for lengths beyond its
tagged bytes count or native allocation-size bounds. It checks integer fit
before allocating, whereas CPython allocates before converting the integer.
Representable allocations use the existing bytes allocator and may terminate
the VM if slab mapping fails. Recoverable allocation failure is tracked in
[#157](https://github.com/runehol/clovervm/issues/157).

`int.from_bytes(bytes, byteorder='big', *, signed=False)` accepts stored
bytes and bytearray payloads, supported `__bytes__` hooks, and supported
iterables of byte values. Iterable items can use the existing special-call
path for `__index__`. Sequence-only iteration fallback and the general buffer
protocol remain unsupported. A subclass call passes the decoded integer to
the subclass constructor after successful conversion.

### BigInt support is not yet complete Python `int` semantics

Python integers have arbitrary precision across parsing, arithmetic, indexing,
hashing, conversions, and protocol dispatch. clovervm has heap `BigInt` values
and promotes many arithmetic overflow paths out of the tagged SMI range, but the
BigInt surface is still partial.

Known remaining gaps include APIs that still require SMI-sized values, non-SMI
BigInt indexing, and range support. Integer hashing and arbitrary-key public
dictionaries are implemented.

Reason: the first BigInt slice added the representation and core arithmetic
surface without converting every integer consumer in the runtime.

To close: complete the remaining integer-protocol consumers and remove SMI-only
argument paths where Python accepts wider integers.

## Exceptions

### Ordinary hierarchy with generic exception behavior

The ordinary builtin hierarchy is checked against CPython 3.14.5. It includes
`ArithmeticError` (`FloatingPointError`, `OverflowError`, `ZeroDivisionError`),
`LookupError` (`IndexError`, `KeyError`), `SyntaxError` → `IndentationError` →
`TabError`, `BufferError`, `EOFError`, `MemoryError`, `ReferenceError`, and
`RuntimeError` children `RecursionError` and `PythonFinalizationError`.
`Warning` derives from `Exception`, with direct children `BytesWarning`,
`DeprecationWarning`, `EncodingWarning`, `FutureWarning`, `ImportWarning`,
`PendingDeprecationWarning`, `ResourceWarning`, `RuntimeWarning`, `SyntaxWarning`,
`UnicodeWarning`, and `UserWarning`. `KeyboardInterrupt` remains a direct
`BaseException` child, outside `Exception`.

Default-allocated exception constructors capture the original positional `args`
before binding and calling `__init__`. Custom Python initializers therefore see
those arguments even when they omit a base initializer. Reinitializing a subclass
only changes the fields assigned by its initializer, leaving `args` unchanged
unless it explicitly calls the native base initializer.
`StopIteration.value` starts as `None` during allocation and is set by the native
`StopIteration.__init__`; internal exception factories still construct their
fully initialized values directly. `KeyError` still uses generic string
conversion rather than quoting a single argument with `repr`. The syntax-error
family still uses generic constructors and formatting, without CPython's structured location fields or
argument validation. Exception `args` remains read-only. Specialized constructor
attributes for existing classes such as `ImportError`, `NameError`, and
`AttributeError` are also incomplete.

Registration does not add runtime detection or production: recursion-limit
checks, warning emission, finalization detection, and emergency `MemoryError`
allocation are absent. Ordinary allocation failure is not converted into the
new `MemoryError` class.

`SystemExit` derives directly from `BaseException`. Its writable `code` uses
ordinary attributes with a class default of `None`, so deletion follows
ordinary attribute rules. Passing a tuple to `sys.exit()` preserves its
argument values and, for a multi-item tuple, the original object as `code`.
The `args` tuple may be rebuilt. The C file and string runners treat an
uncaught `SystemExit` as successful completion and can return the mapped exit
code. Normal completion writes 0, and an ordinary execution error writes 1.
The launcher returns the resulting code and reports non-integer payloads to
the current `sys.stderr`, with process stderr as a fallback. C embedders can
opt into reporting. The default managed stderr uses strict UTF-8, while
CPython's default stderr uses backslash replacement for encoding errors.

Remaining families outside this slice are `UnicodeTranslateError`,
`GeneratorExit`, `StopAsyncIteration`, `BaseExceptionGroup`, and
`ExceptionGroup`. Implicit exception context is available on supported raise
paths. Full chaining behavior, explicit `raise ... from`, traceback objects,
and signal handling remain separate work.

### Explicit warning locations

`warnings.warn_explicit` accepts a source filename and signed 32-bit integer
line number. It accepts an existing `Warning` instance or constructs one from
a `Warning` subclass and a message. Custom index coercion and the CPython
extension's behavior for categories outside the warning hierarchy are outside
the supported surface.

`simplefilter` and `resetwarnings` govern explicit emissions. The first
matching category and line filter determines the action. A supplied registry
keeps repeat suppression across calls and refreshes on a filter change. For
`once`, calls without a registry share a module-level registry. The filter list
uses empty message patterns and exact module names for its built-in filters.
Pattern filters and startup options are pending.

`showwarning` writes to the current `sys.stderr` or a supplied stream.
`formatwarning` can include a supplied line of source. Automatic source lookup
and allocation diagnostics are pending, so `module_globals` and `source` do not
provide additional output. Caller-based `warn` requires runtime caller
information. `catch_warnings` and runtime-generated warnings are pending.

### One-shot text codecs are limited to UTF-8 and Latin-1

`str.encode` and `bytes.decode` support UTF-8 and Latin-1, their standard aliases,
and normalized encoding names. The defaults are `encoding="utf-8"` and
`errors="strict"`; both options accept keywords. Other error policies explicitly
raise `NotImplementedError`, even on valid or empty input, rather than silently
ignoring unsupported handlers. Unknown encoding names raise `LookupError`, apart
from CPython's empty-bytes decode shortcut which skips encoding lookup. Argument
types and embedded NULs are still checked before that shortcut.

Strict conversion failures produce `UnicodeEncodeError`/`UnicodeDecodeError`
with canonical encoding names, absolute source positions, and encoding-specific
reasons. Adjacent encoding failures share an error span, including across scratch
boundaries. Errors retain the original immutable input object (including bytes
subclasses), rather than copying a decode payload as CPython does. Results are
exact builtin bytes/str values. Conversion measures before allocating the final
result, then uses bounded native scratch buffers. String storage bridges through
real `char32_t` objects using `memcpy`; this requires the current 32-bit string
representation. No `wchar_t`/`char32_t` pointer aliasing is used.

A codec registry, public `codecs`/`encodings` modules, Python incremental wrappers,
other encodings/error handlers, constructor encoding overloads, and text I/O
remain deferred.

### Unicode exception fields use ordinary overflow attributes

`UnicodeError` derives from `ValueError`; `UnicodeEncodeError` and
`UnicodeDecodeError` derive from `UnicodeError`. All three reuse the existing
`ExceptionObject` layout. The specialized constructors accept five positional
arguments and store the exact supplied objects in both `args` and the ordinary
overflow attributes `encoding`, `object`, `start`, `end`, and `reason`.
Unlike CPython, construction performs no type validation, index conversion,
range checks, or bytearray snapshotting, and invokes no conversion callbacks.
Mutable inputs remain shared with the caller. Formatting checks that the payload
is a string (encode) or bytes (decode), and that positions are stored integers
within signed platform-size bounds, before reading character or byte storage.

The fields intentionally lack CPython's typed member descriptors: assignment may
store any value, deletion removes the attribute, and instance dictionaries expose
the fields. Formatting validates payload and positional fields before accessing
the input. Fields become present during initialization rather than defaulting to
CPython's uninitialized native field values after a direct `__new__` call.
Inherited `args` remains read-only under the existing exception contract;
`BaseException.__init__` can update it independently of the structured fields.
The shared [native-subclass descriptor execution limitation](descriptor-execution.md#open-attribute-access-initiated-by-native-code)
is not changed by these classes. `UnicodeTranslateError`, encoding/decoding
operations, and automatic production of Unicode exceptions remain deferred.

### OSError fields use ordinary latent attributes

The POSIX OSError hierarchy and IOError/EnvironmentError aliases share one native
layout, including Python subclasses. Constructors select errno-specific classes
only for exact OSError, preserve filename/filename2 and args conventions, and
support inherited native allocation with a custom Python initializer. Custom
Python __new__ plus __init__ still depends on the general constructor protocol.

errno, strerror, filename and filename2 start as latent stable slots with
class-level None defaults. characters_written starts latent without a default.
Setting/deleting these fields uses ordinary attribute and shape transitions;
class defaults may be shadowed or overridden by Python subclasses. This
intentionally differs from CPython's member descriptors: class introspection
returns defaults, instance dictionaries expose ordinary present slots, and
characters_written assignment accepts any Python value instead of coercing a
platform-sized integer. Native constructor progress counts accept builtin
ints/bools/int subclasses within signed platform-size bounds; general custom
numeric/index protocols remain unsupported. Out-of-range native constructor
progress counts raise ValueError. Errno selection uses normal dictionary lookup,
including builtin int-subclass hash/equality/truth callbacks. Formatting uses native instance
presence, never inherited default values. Windows winerror is not exposed.

The existing POSIX os syscall wrappers translate failures into the appropriate
OSError subclass, retaining the original filename objects (both for rename).
The native-module C API provides `clover_raise_os_error` for this translation.
Argument-validation and allocation-error policies remain separate. Internal
generic exception factories allocate the correct OSError storage and retain raw args without invoking public
constructor parsing or errno-based class selection.

### Native FileIO is a bounded POSIX slice with explicit cleanup

`io.FileIO` / `_io.FileIO` provides native unbuffered binary I/O using one shared
fixed-slot/native-field layout. Descriptor ownership transfers after successful
construction. Explicit close and context-manager exit release owned descriptors;
construction failures close descriptors opened during that attempt. Abandoned
streams are intentionally not closed by reclamation or VM teardown.

Native IOBase/RawIOBase form the FileIO base hierarchy; native BufferedIOBase
is a sibling of RawIOBase with no additional fields. Its readinto/readinto1
fallbacks support bytearray destinations only. The common base provides
close/flush, capabilities, context management and state checks; generic
raw read/readall fallbacks and FileIO.readall are available; line iteration remains
deferred. RawIOBase.read rejects a count exceeding a callback-resized buffer's
current length rather than copying beyond it. Base subclasses support custom
Python initializers with the inherited native allocator. The native I/O
classes expose closed through read-only slots. FileIO supplies descriptor-aware
isatty. Truncate remains deferred.
Managed BufferedReader and BufferedWriter provide binary buffering. They expose
read-only Python properties for raw, name, mode, and closed. The latter three
read from the attached raw stream. After detach, raw is None and the other
properties raise ValueError. Context entry checks the public closed attribute.
Buffered operations keep their private attachment and lifecycle checks. If raw
close fails and the raw stream still reports open, the public closed property
reflects that result while the private close flag prevents another close
attempt. CPython can retry the raw close in this case. Class access exposes
Python property objects with managed getters. Calling a callable returned by a
property requires reading the attribute before calling the result.
The managed attachment uses a reserved CloverVM attribute name that remains
visible to Python. Failed initialization can expose a different raw attachment
from CPython.
FileIO.readinto accepts
bytearray destinations using a synchronous
native borrow; general writable-buffer inputs remain deferred. FileIO accepts
string paths and stored integer descriptors; bytes
paths, path/index protocols, general write buffers, unbounded FileIO.read, custom
FileIO initializers and reinitialization are deferred. FileIO subclasses inherit
the native constructor
and can override methods and store additional attributes. See
[Native FileIO](file-io.md) for operation, validation, attribute-introspection and
platform boundaries.

### Open supports one-way POSIX streams

`io.open` and `builtins.open` expose the same managed function. It accepts
UTF-8-encodable string paths and objects whose `__fspath__` returns such a
string. Argument conversion for mode, buffering, text options, and closefd
precedes path conversion. Opening supports one of `r`, `w`, `a`, or `x`, with
optional `b` or `t` before or after the access letter. Paths require truthy
`closefd`. The factory rejects surrogate code points. Filesystem
surrogateescape is outside this subset.
Descriptors, bytes paths, custom openers, and update modes
are outside the factory's supported surface.

Binary streams accept zero buffering for raw I/O. Explicit sizes above one
set the binary buffer capacity. Negative values use `io.DEFAULT_BUFFER_SIZE`
and enable line buffering for text terminals. Text buffering of one also
enables line buffering. CPython additionally sizes the default buffer using
the device block size and warns for binary buffering of one. CloverVM raises
ValueError for that setting before opening the path.

Text streams use sequential `TextIOWrapper` with strict UTF-8 and its existing
newline support. The factory rejects malformed mode and option strings and
binary text options before opening. Unbuffered text, illegal newline values,
and unsupported codecs or error handlers fail after the raw open, so a
created or truncated file keeps that filesystem change. The factory closes
the outermost constructed stream and preserves the setup exception if
cleanup raises. Callers own a returned stream and close it explicitly or
with a context manager.

### String and binary line/tab methods

`str`, `bytes` and `bytearray` support `splitlines(keepends=False)` and
`expandtabs(tabsize=8)`, including named keywords, against CPython 3.14.10.
String line splitting recognizes LF, VT, FF, CR, U+001C–U+001E, U+0085,
U+2028 and U+2029; binary splitting recognizes CR and LF only. CRLF is one
boundary, and a final boundary adds no trailing empty result. `keepends` uses
ordinary truth conversion, including callbacks, before native payload access.
A bytearray mutation in that callback is visible to the split. Existing VM
truth-conversion limits still apply, including the deliberately retained
[older NotImplemented behavior](#notimplemented-retains-its-older-boolean-behavior)
and non-integer length-result coercion limits.

Tab expansion counts stored code points for strings and bytes for binary data;
only CR and LF reset columns. Nonpositive sizes remove tabs. Sizes accept
stored ints, bools and int-subclass payloads within signed 32-bit bounds;
custom non-int `__index__` is unsupported and raises `TypeError` without calling
it. Conversion and range checks apply even to empty inputs and inputs without
tabs. Results have the corresponding base type. Exact strings without tabs
retain their identity, as do exact empty bytes; nonempty binary tab-expansion
results are fresh, and
bytearray line results are independent mutable copies. Exact immutable inputs
can be reused for a whole-input split line, including a retained final boundary.
Incidental empty/single-character interning identities are not promised.
Bytearray subclassing retains its existing unsupported status.

Shared character templates handle boundary scanning and two-pass tab expansion;
type-owned wrappers retain receivers, allocate results and reacquire payloads
after allocation. Output arithmetic is checked against native storage and tagged
length limits before allocation and raises `OverflowError` on overflow. Actual
allocation exhaustion retains the existing VM allocator policy; recoverable
`MemoryError` parity is outside this slice. No buffer exports, new conversion
protocols, object layouts or dispatch changes are introduced.


### Binary hex formatting

`bytes.hex(sep, bytes_per_sep=1)` and `bytearray.hex` return an exact string
and support positional or keyword separator and grouping arguments. Leaving
out `sep` suppresses separators. Explicit `None` raises `TypeError`. Grouping
accepts stored int, bool and int-subclass payloads in the signed 32-bit range.
Custom `__index__` remains unsupported. The methods accept one ASCII character
or byte as a separator, including NUL. `binascii.hexlify` also accepts Latin-1
separators because it returns bytes.

As in CPython 3.14.10, grouping conversion precedes the separator's length
check, which can run a Python `__len__` callback. CloverVM reads bytearray
storage after the callback returns, so a successful resize or in-place edit
affects the result. CPython allows in-place edits and raises `BufferError` on
resize during that callback. Bytearray subclass construction remains
unsupported. Result sizes above VM string storage limits raise `OverflowError`,
and actual allocation exhaustion follows the existing VM allocator policy.

## Base85 subclass normalization

`base64.b85encode` and `base64.b85decode` consume stored bytes payloads,
including bytes subclasses, rather than invoking subclass length, indexing,
addition or conversion hooks. ASCII decoding similarly bypasses str-subclass
encoding hooks. CPython 3.14.10's managed Base85 implementation can observe
length/addition hooks and calls `str.encode` for text inputs. These exclusions
follow the existing bounded Base16/32 normalization policy; general buffers,
memoryview, custom conversion protocols and bytearray subclasses remain
unsupported. Builtin bytearray data is snapshotted before encoding, so a pad
truth callback may resize the original without changing the encoded result.
The callback runs only for an incomplete four-byte input group, after the
input has been consumed, matching CPython. No native buffer export is held.


### Ascii85 uses the same stored-payload boundary

`base64.a85encode(b, *, foldspaces=False, wrapcol=0, pad=False, adobe=False)`
and `a85decode(b, *, foldspaces=False, adobe=False, ignorechars=b' \t\n\r\v')`
share Base85's stored bytes/subclass, builtin bytearray and ASCII-text decoder
normalization policy. Subclass framing, length, indexing, addition and string
encoding hooks are bypassed; general buffers and bytearray subclasses remain
unsupported. Custom wrap-width `__index__` is outside the existing `operator.index`
subset. Existing `operator.index` (imported only when wrapping) validates
widths; range steps and slice bounds are limited by output length, so arbitrarily
large builtin integer widths work.
Supported builtin numeric widths retain reference clamping and errors.
Managed argument-binding/type-error wording can differ from CPython.

The encoder shares bounded radix arithmetic with `b85encode`; decoders remain
separate. Encoding freezes mutable input before option callbacks. `foldspaces`
is truth-tested for each nonzero word, including words other than four spaces;
`pad` is tested only for a partial group, after folding. Adobe and wrapping
options retain their separate conditional evaluations. Decoding normalizes text
before the Adobe callback, freezes binary input after that callback and framing,
and scans an immutable copy. Later fold/membership callbacks cannot alter this
copy, but `ignorechars` itself stays live and uses ordinary membership dispatch.
Its validation is lazy: digits and enabled shorthand take precedence. Default
ignored characters exclude form feed, matching CPython 3.14.10.

Fixed literals replace CPython's repeated padding bytes; no binary repetition,
struct module, Cartesian lookup table, native API, buffer export, or GC change
is required. Managed per-byte processing and result lists remain linear in the
input/output size; no native-codec throughput claim is made. Z85 and file/legacy
line-wrapping APIs remain outside this slice.

### Geometric mean inherits managed math accuracy and numeric limits

`statistics.geometric_mean(data)` follows CPython 3.14.10 validation and special
value policy using a private managed iterator, existing `math.log`/`math.fsum`,
and final `math.exp`. Zeros (including negative zero) count toward the sample:
finite data mixed with zero returns positive zero, zero mixed with positive
infinity returns NaN, and NaN takes precedence over zero. These values do not
short-circuit consumption or hide later source/type/negative-input errors.
Empty data raises StatisticsError. Negative inputs normally raise StatisticsError
with the original value in `args`; huge negative integers can first raise
OverflowError through `math.isnan`, matching the builtin reference behavior.
StopIteration from source acquisition or validation callbacks becomes RuntimeError,
as in the reference generator; ordinary source exhaustion ends the stream.

Builtin int/bool/float values and numeric subclasses use the existing math
payload policy. Comparisons still use ordinary dispatch, but custom conversion
hooks, Decimal/Fraction, and unsupported iterable protocols remain excluded.
The adapter retains only the current input and source, rather than accumulating
input history. Exact refcount-dependent finalization and generator frame metadata
are not reproduced.

No input product is formed, avoiding naive product overflow/underflow. Results
still inherit binary64/log/exp rounding and platform libm differences. In
particular, the existing huge-integer log normalization can differ from CPython
by one log ULP, which exp can amplify: `[10**1000, 1, 1, 1]` currently yields
`9.999999999998855e249`, 720 result ULPs below the rounded exact mean `1e250`,
while CPython 3.14.10 yields `9.999999999999991e249`. Tests use independent
high-precision Decimal expectations, exact range/cancellation identities and
explicit per-fixture ULP budgets; they do not establish universal correctly
rounded results or bit identity with CPython.

## URL percent conversion uses stored payloads and existing strict codecs

`urllib.parse` provides `quote_from_bytes(bs, safe='/')`,
`unquote_to_bytes(string)`, `quote(string, safe='/', encoding=None, errors=None)`
and `quote_plus(string, safe='', encoding=None, errors=None)`, referenced to
CPython 3.14.10. The package does not provide URL parsing/result classes,
networking, query parsing/encoding, or text `unquote`/`unquote_plus`.

Inputs are stored str/bytes payloads (including subclasses) and builtin
bytearrays. Input-subclass length, indexing, iteration, membership, encoding,
stripping, decoding and splitting hooks are bypassed. Empty text passed to
`quote` is returned unchanged, including subclass identity. Unchanged exact bytes
passed to `unquote_to_bytes` retain identity. Bytearray subclasses, general
buffers/memoryview and arbitrary input conversion protocols are excluded.
Ordinary invalid inputs without a `split` attribute retain `AttributeError` in
`unquote_to_bytes`; duck objects with that attribute are not accepted as inputs.
General class-call/descriptor limitations remain separate VM concerns.

Text quoting delegates to the existing UTF-8/Latin-1 codecs with strict errors
and their supported aliases. Other encodings raise `LookupError`; non-strict
error policies raise the existing `NotImplementedError` when encoding is reached.
The empty-text shortcut returns before checking unused safe/codec options.
Binary quoting rejects non-None encoding/errors options, including empty inputs.
Unescaped text in `unquote_to_bytes` is encoded as strict UTF-8.

Safe strings use stored ASCII characters directly, ignoring non-ASCII characters
and bypassing custom `encode` hooks. This is local character filtering, not an
ASCII codec or an `ignore` error handler. Non-string safe values use ordinary
iteration and byte construction after filtering values >= 128; unsupported
custom element conversion protocols remain subject to the existing bytes
constructor limits. Safe-iterator callbacks finish before mutable input is
snapshotted. `quote_plus` preserves the no-space str/bytes shortcut and otherwise
performs `safe + space` before calling `quote`, so safe addition callbacks and
errors retain their order; builtin bytearray always takes the addition path.
These callbacks can reenter without sharing a mutable quoter/decode cache.

All RFC 3986 unreserved characters remain safe; escapes use uppercase hex.
Malformed or incomplete escapes in str/bytes are preserved bytewise. As in
CPython 3.14.10, `unquote_to_bytes` returns bytes for a bytearray without `%`, but
raises `TypeError` for any bytearray containing `%`, even an incomplete/invalid
escape. This preserves the reference's unhashable-bytearray lookup error by
explicit policy; no lookup table dependency is introduced.

The implementation is managed Python with linear per-byte work, temporary lists
and a per-call safe lookup table; it makes no native-throughput claim. Interpreter
assertions, safe callback mutation/reentry cases and explicit slice-limit tests
also run with every-safepoint reclamation. Run
`python3.14 tests/host/test_urllib_percent.py --vm build-debug/src/clovervm` for
CPython 3.14.10 signatures, shared assertions and deterministic differential
coverage against the real VM package. Managed argument-binding/type-error wording
may differ from CPython.

## Explicit garbage collection

[CPython's `gc.collect(generation=2)`](https://docs.python.org/3.15/library/gc.html#gc.collect)
accepts generations 0 through 2 and reports how many unreachable objects
the collector found.

CloverVM accepts any stored integer, including booleans and integer
subclasses. It does not invoke custom `__index__` methods. A negative
generation posts no request and does not suppress automatic collection.
Zero requests a minor collection. Positive generations, including the
default of 2, request a full collection. The VM services requests before
the caller resumes. A pending full request or pressure requiring a full
collection takes precedence.

A minor promotes surviving young objects and leaves old objects in place.
An unreachable cycle that has already survived a minor can therefore keep
a weak reference live until a full collection. See the
[request and lifetime tests](../tests/test_thread_state.cpp).

Successful calls always return integer zero. The moving collector reclaims
source heaps in bulk without counting dead objects. To check whether a
target survived, inspect a weak reference after collection.
