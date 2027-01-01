# Function Call Adaptation

| Field | Value |
|---|---|
| Document type | Architecture contract |
| Status | Accepted |
| Implementation | Implemented |
| Scope | Python signature binding, argument expansion, defaults, collectors, and call-site caches |
| Owning layers | Parser/AST, codegen, function metadata, runtime adaptation, and interpreter |
| Validated against | `f97258db` (2026-12-04) |
| Supersedes | N/A |

CloverVM has separate positional, explicit-keyword, and expanded-call paths for
Functions, eligible constructor thunks, attribute method calls, and ordinary
instances with a plain Function as `__call__`. They all enter the same managed
frame convention. Calls without expansion keep their existing opcodes and avoid
constructing expansion transport.

[Function Calling Convention](function-calling-convention.md) owns frame layout,
register encoding, alignment, and entry/return. [Call Argument Temporaries and
Lazy Tracebacks](call-argument-temporaries-and-lazy-tracebacks.md) owns call-span
lifetime and traceback preservation. This document describes the implemented
adaptation above those contracts.

## Ownership by layer

| Layer | Responsibility |
|---|---|
| Parser/AST | Signature groups and ordered positional, starred, keyword, and double-starred arguments |
| Codegen | Evaluation order, rooted temporaries, container-building precode, call opcode selection |
| Function metadata | Parameter layout, keyword-bindable names, default locations and values |
| Runtime adaptation | Binding validation, native plans, defaults, varargs and keyword collectors |
| Call-target resolver | Function selection, receiver binding, and lookup dependencies |
| Interpreter | Attribute-method lookup, IC replay, argument staging, frame publication and dispatch |

The native binder receives an already-resolved Function. It does not perform
attribute lookup or duplicate callable resolution.

## Signature and default metadata

Parameter slots follow these groups:

```text
positional-only | positional-or-keyword | *args | keyword-only | **kwargs
```

Absent collectors occupy no slot. `FunctionSignature` records the group counts,
collector flags, `first_default_slot`, and `default_presence_mask`. `CodeObject`
owns the signature and `FunctionKeywordRemap`; `Function` keeps a hot signature
copy and positional arity bounds. Function code/signature is currently immutable
from Python.

`FunctionKeywordRemap` contains interned parameter names and logical parameter
indices for positional-or-keyword and keyword-only parameters, in declaration
order. Positional-only parameters and the `**kwargs` collector are excluded.
An incoming keyword matching a positional-only name is therefore unmatched: it
is collected by `**kwargs` when present, or rejected otherwise.

Default expressions are evaluated when the Function is created. Its defaults
tuple is a slot-indexed suffix beginning at `first_default_slot`:

```python
def f(a, b=5, *args, c=6, d=7): ...
```

```text
parameter slots:       a, b, args, c, d
first_default_slot:    1
defaults tuple:        (5, None, 6, 7)
default_presence_mask: 0b1101    # Bit zero describes the first tuple entry.
```

`None` placeholders keep ordinary tuples free of VM sentinels. The mask
separates placeholders from real defaults, including an actual `None` default.
Default values are copied by reference from the current Function; caches do not
freeze them.

## Positional and explicit-keyword calls

Calls without expansion use `CallPositional` or `CallKeyword`. Attribute
calls use `LoadMethod` followed by `CallMethodPositional` or
`CallMethodKeyword`. Codegen saves the callable and, for a method,
the receiver slot. It appends each argument as its value becomes available.
Positional values come first, followed by explicit keyword values in source
order. The instruction addresses the two spans independently. Names are a
constant tuple of interned strings fixed by the instruction.

For example, this caller:

```python
def caller(f):
    return f(10, c=30, b=20)
```

generates the following body (`p0` is `f`):

```text
Mov r0, p0
MovSmi r1, 10
MovSmi r2, 30
MovSmi r3, 20
CallKeyword r0, {r1:1}, kw_values={r2..r3}, kw=("c", "b"), keyword_call_ic[0]
Return
```

Here `r1` holds the positional value and `r2` and `r3` hold the keyword values.
The target signature determines where `c` and `b` are written. For a call with
only positional arguments, codegen stages the outgoing values and emits
`CallPositional`, with no keyword span or names tuple.

These examples are taken from the bytecode printer, with offsets and unused
epilogues omitted, compact `StarN` moves written as `Star rN`, and string
constants shown by value where helpful. Register numbers can differ with
surrounding expressions.

`FunctionCallAdaptation` selects the ordinary entry work:

| Tier | Work after successful validation |
|---|---|
| `FixedArity` | Copy positional arguments into the outgoing vector |
| `Defaultable` | Fill missing defaults before entry |
| `Full` | Fill defaults and initialize `*args` and/or `**kwargs` |

`**kwargs` never absorbs excess positional arguments. Positional
calls to such a signature allocate a fresh empty keyword dict. The full path
packs extra positional arguments into a tuple.

`FunctionCallInlineCache` guards callable identity or receiver shape, the
supplied positional count and any lookup validity dependency. On a miss,
the interpreter validates the receiver-adjusted arity before caching the
resolved function, receiver binding and native adaptation entry. Both
misses and hits tail-call that entry. The collector traces the function
and guard references. The entry is a static handler address.

The [adaptation list](../src/object_model/function_call_adaptation.def)
generates positional, keyword and implicit entries for each strategy.
Use `adaptation_kind` on a positional or keyword entry to recover the
strategy. Both receive the function in the dispatch argument and the
borrowed cache pointer in the code argument. The general binder recovers the
caller's code object from `fp[-2]` and decodes source spans from the call
PC. For narrow `CallPositional` with zero through four arguments, a
`FixedArity` plan and no inserted receiver, the cache selects an
arity-specific assembly stub that reserves and copies the arguments
directly. The shared call stub selects the executable entry after binding,
so a tier change leaves the cached entry valid.

`KeywordCallInlineCache` also stores a zero-based destination for each
explicit keyword, the keyword count and `default_fill_start_slot`.
The call-site constant fixes the names. Both explicit and expanded calls
use `UnmatchedKeyword` (`-1`) for keys destined for `**kwargs`.
Index zero always names the first parameter.

On a keyword miss, the runtime rejects excess positional arguments,
resolves names through the remap, rejects duplicate fills and unexpected
keywords without `**kwargs`, then checks required parameters. Only a valid
plan replaces the live cache and its entry. Uncached calls apply their
local plan directly, within its C++ lifetime. The binder copies defaults,
builds `*args` and `**kwargs` when needed and places the keyword values.
Placeholder defaults are overwritten before the callee can observe its frame.

## Expanded-call transport

Codegen lowers mixed and repeated `*iterable`/`**mapping` sources into:

```text
argument expressions and expansion callbacks
    -> exact positional tuple + fresh exact keyword dict
    -> native binding plan or cached plan
    -> callee-owned parameter slots
    -> ordinary frame entry
```

Both containers are always present, including a fresh empty keyword dict for
`f(*args)`. Keyword preparation copies string-subclass keys to exact strings.
Valid calls carry an exact dict with string-keyed storage. Non-string keys
survive construction in general storage, which call entry rejects after
resolving the target and before binding arguments.

Two adjacent logical registers hold the tuple and dict. With the current
register encoding they are `fp[containers_reg]` and `fp[containers_reg - 1]`.
The callable, optional receiver, and both containers stay in the caller. Both
instructions encode a target register, the first transport register,
and an expanded-call IC. After validation the binder reserves the outgoing
argument vector below the caller’s frame.
`CallExpanded` reads the callable from the target register. `CallMethodExpanded`
also reads the receiver from the next logical register. The shared handler uses
the container sizes for the argument counts and returns in the accumulator.

### Evaluation and positional construction

For a straight call, codegen evaluates and roots the callable before arguments.
For an attribute call, `LoadMethod` resolves the attribute before argument
evaluation. Codegen keeps the callable and optional receiver live through
argument construction. See
[direct method calls](call-argument-temporaries-and-lazy-tracebacks.md#direct-method-calls).

Positional expressions, including starred sources, are evaluated before keyword
expressions even when a starred argument appears textually after a keyword.
Scope analysis follows that same order. Conversion timing has two paths:

- **Exactly one starred positional source and no ordinary positional values:**
  evaluate/root the source, construct all keywords, then convert it to a tuple.
- **Other expanded calls:** append ordinary positional values and extend starred
  sources into a list builder, then convert it to a tuple before keywords. With
  no positional sources, create an empty tuple instead.

Thus `f(*source, x=value())` runs `value()` before iterating `source`, whereas
`f(0, *source, x=value())` iterates first. The source expression runs before
`value()` in both cases.

#### Lone positional expansion with keywords

```python
def caller(f, args, kwargs):
    return f(*args, **kwargs)
```

```text
Mov r0, p0                       # f
Mov r1, p1                       # Save args without iterating yet.
Ldar p2                          # kwargs
BuildCallKeywords r0, r2         # Install a fresh keyword dict in r2.
ToExactTuple r1                  # Reuse an exact tuple, otherwise iterate.
Star r1                          # Conversion returns in the accumulator.
CallExpanded r0, containers=r1, expanded_call_cache[0]
Return
```

`r1` and `r2` hold the tuple and dict.
Keyword construction precedes tuple conversion. For
`f(*args)` without keywords, the `Ldar`/`BuildCallKeywords` pair is replaced by
`CreateDict {r2:0}` and `Star r2`; a fresh empty dict is still supplied.

#### Mixed positional and keyword construction

```python
def caller(f, items, value, extra):
    return f(1, *items, flag=value, **extra)
```

```text
Mov r0, p0
CreateList {r1:0}
Star r1
LdaSmi 1
ListAppend r1                    # Append the accumulator value.
Ldar p1                          # items
ListExtend r1
ListToTuple r1                   # Replace the builder register in place.
Mov r3, p2                       # Evaluate the explicit keyword value.
CreateDict {r2:0}
Star r2
AddCallKeyword r0, r2, "flag", r3
Ldar p3                          # extra
MergeCallKeywords r0, r2
CallExpanded r0, containers=r1, expanded_call_cache[0]
Return
```

Here iteration and list-to-tuple conversion finish before keyword construction.
`AddCallKeyword` and `MergeCallKeywords` write directly into `r2`; their `None`
accumulator result does not need storing. A duplicate `flag` in `extra` fails
during the merge, before call entry.

`ListToTuple` copies element references without mutating the source list.
`ToExactTuple` reuses an exact tuple by identity; `ToExactList` reuses an exact
list by identity. Their guards use root shapes cached on `ThreadState`.
Every other input, including container subclasses, goes through managed
iteration so iterator overrides run. Tuple conversion collects through a list
builder before allocating the fixed-size tuple.

`ListExtend` has native exact-tuple/list paths. Self-extension uses the original
list extent. Other sources enter the VM-owned `_clover_list_extend` helper.
Iteration failures propagate with already appended elements retained.
The conversion helpers are `_clover_iterable_to_exact_tuple` and
`_clover_iterable_to_exact_list`, compiled from trusted Python source. Their
append/conversion intrinsics lower directly to bytecode.

### Keyword construction

All keyword construction maintains one fresh, call-owned exact dict. The first
mapping uses `BuildCallKeywords`; later mappings use `MergeCallKeywords`.
Explicit values use `AddCallKeyword`. Build and Merge read their source from
the accumulator; Add reads its value from a register. They leave the destination
dict in its register and return `None` in the accumulator.

Preparation rejects duplicate names without overwriting existing values.
The context register holds the saved callable and supplies duplicate-keyword and
mapping-error context without signature resolution.

#### Multiple mappings and an explicit keyword run

```python
def caller(f, first, left, right, last):
    return f(**first, a=left(), b=right(), **last)
```

The generated body evaluates both explicit values before inserting either:

```text
Mov r0, p0
CreateTuple {r1:0}
Star r1
Ldar p1                          # first
BuildCallKeywords r0, r2
Mov r5, p2                       # left
CallPositional r5, {r5:0}, call_ic[0]
Star r3
Mov r5, p3                       # right
CallPositional r5, {r5:0}, call_ic[1]
Star r4
AddCallKeyword r0, r2, "a", r3
AddCallKeyword r0, r2, "b", r4
Ldar p4                          # last
MergeCallKeywords r0, r2
CallExpanded r0, containers=r1, expanded_call_cache[0]
Return
```

If `first` already contains `a`, both `left()` and `right()` have run when the
first insertion fails, before processing `last`. Positional-versus-keyword
parameter conflicts are detected later by binding.

String-subclass keyword keys are copied to exact strings using their stored
contents. This deliberately ignores subclass equality and hashing when
matching keyword names, and collectors receive the exact string instead of
the original subclass object. Equal normalized names are duplicates during
construction, including two entries in the first source.

**Exact dict sources.** The first mapping uses `Dict::copy()` for a
string-keyed source, or for a general source with non-string keys and no
string-subclass keys. This preserves key identity, order, values, and stored
hashes without callbacks. Other general sources are rebuilt through the
same insertion path as a later merge, which gives valid transports
string-keyed storage. Exact string-keyed merges use native
uniqueness operations. General storage uses managed known-hash insertion
with rich equality and restartable probes. A normalized key uses the exact
string's hash instead of the source entry's stored hash.

Rebuilding the first exact dict when it contains a string-subclass key can
invoke equality on its other keys, including non-strings. An exception from
that comparison can stop evaluation before a later keyword source runs.
This difference from CPython's exception order is intentional. Non-string
keyword validation itself still happens at call entry.

General-storage merge retains the current key/value/hash in managed registers
and traverses native entries by numeric index, never holding an entry pointer
across callbacks. After each successful insertion it compares the source entry
count with its initial count and raises
`RuntimeError("dict mutated during update")` on a change. Callback or duplicate
errors take precedence. Value replacement and same-size mutations are accepted;
source generation changes are not an extra rejection condition. Destination
probe-generation checks restart invalidated probes.

**Generic mappings, including dict subclasses.** The managed
`_clover_merge_call_keyword_mapping` helper:

1. Calls `source.keys()`, translating `AttributeError` around that call,
   including its body, into a contextual mapping `TypeError`.
2. Applies `ToExactList` before fetching any values. An exact list is reused;
   other iterables are fully materialized into a fresh list.
3. Uses an ordinary iterator over the live list. For each key, normalizes
   the name and checks for a duplicate before fetching `source[original_key]`.
   It inserts the value under the normalized name.

Materialization, value lookup, hashing, and equality are outside the
`AttributeError` translation boundary; their exceptions propagate unchanged.
List replacement, growth, shrinkage, and shifted-entry behavior remain visible
to its ordinary iterator. An iterable of pairs without a mapping interface is
not accepted.

Non-string keys are not rejected during construction. Later keyword sources
still execute, and their duplicate/mapping errors can precede the eventual
non-string-key error at call entry. Partially constructed containers retain
successfully appended/inserted entries until normal lifetime cleanup.

## Expanded binding and container reuse

After resolving the target, shared call entry checks for exact string-keyed
dict storage. General storage raises `TypeError("keywords must be strings")`.
The check happens before container reuse or plan lookup. Preparation has
already evaluated all argument sources.

`build_expanded_call_binding_plan(function, positional_count, keywords)`
asserts string-keyed storage and operates on rooted inputs without writing
outgoing parameters:

1. Mark positional formal slots filled. Visit keywords in insertion order
   and match formal names with native `string_eq`. Reject duplicate formal
   fills and unmatched names without `**kwargs`.
2. Reject excess positional arguments unless `*args` is present.
3. Record defaults for unfilled slots and reject missing required arguments.

This gives keyword errors precedence over excess and then missing arguments.
Earlier argument construction and target resolution can raise first. Only a
successful plan is applied and installed.

The builder's filled-slot scratch uses `absl::InlinedVector<bool, 16>`.

```cpp
struct ExpandedCallBindingPlan {
    std::vector<int32_t> keyword_destinations;
    std::vector<uint32_t> default_slots;
    KwargsAction kwargs_action;
};
```

The plan contains logical parameter indices and flags, no Python references.
Each keyword destination corresponds to an incoming dict entry; unmatched
entries use `UnmatchedKeyword`. Default slots identify values to read from the
Function's current defaults tuple.

`apply_expanded_call_binding_plan` constructs and roots any new
tuple or dictionary before writing outgoing parameters. It inserts
leftover keywords using native string-keyed insertion, then copies the
positional and keyword values, current defaults and bound containers into
the zero-based destination vector.

| `**kwargs` action | Behavior |
|---|---|
| `None` | No `**kwargs` parameter; unmatched keywords were rejected |
| `ReuseTransport` | No keyword matched a named parameter; hand over the fresh transport dict |
| `BuildLeftovers` | Some keywords matched named parameters; allocate a second fresh dict containing only unmatched entries |

Transport is never consumed or pruned. Leftovers retain original key objects
and relative order; all-matched keywords still produce a fresh empty dict.
If a `*args` parameter is present, application reuses the input tuple when it is
exactly the required suffix, otherwise packs a new tuple of the remaining
positional values.

A signature exactly `(*args, **kwargs)` with no implicit receiver prefix takes
the direct entry after the same call-entry shape check. It installs
both original containers directly without a binding plan or another dict.

## Expanded-call IC

The opcode alone cannot select the entry. A method lookup can return the
same function with or without a receiver. The cache checks both the callable
guard and whether the method supplied a receiver. A miss resolves the
function, discards the old plan and selects an entry.

- `op_adapt_expanded_direct` requires exactly `(*args, **kwargs)` and no
  receiver. An instance passed to its own `__call__` counts as a receiver.
- `op_adapt_expanded_general` handles every other case. It consumes a plan
  validated by the opcode before the tail call.

`expanded_adaptation_entry(kind)` maps `ExpandedCallAdaptation::Direct` or
`ExpandedCallAdaptation::General` to its handler. The cache stores only the
entry pointer. Use `expanded_adaptation_kind(entry)` to recover the strategy
from a populated cache.

Both entries receive the effective receiver in the accumulator, the
function in the dispatch argument and the borrowed cache pointer in the
code argument. They load the caller's code object from `fp[-2]`, decode the
container register and instruction length from the bytecode, reload the active
dispatch table and reserve the vector. When an uncached call needs a plan,
the same handler validates and applies it so its address never crosses a
tail call.

The cache owns at most one plan through a `unique_ptr`.

```cpp
struct ExpandedCallCachedPlan {
    uint32_t positional_count;
    std::vector<Member<TValue<String>>> keyword_names;
    ExpandedCallBindingPlan plan;
};
```

The cache retains the ordered keyword names. Each call reads the current
values and defaults. The function's immutable signature needs no version
check.

For general binding, a hit requires matching total positional count,
keyword count, and ordered key contents. `string_eq` accepts equal
noninterned names. On a hit, apply the stored plan directly. On a miss,
validate a local plan and construct the cache entry that retains the keyword
names before replacing the old plan. Invalid arguments leave the previous
plan for the same guarded target intact.

Replacement, cache clearing and CodeObject destruction discard the native
entry. IC copies deep-copy entries because `BytecodeDecoder` snapshots the
tables. Moves transfer ownership. The CodeObject visitor traces the keyword
names alongside `CodeObject::constant_table`.

## Methods, constructors, and runtime boundaries

`LoadMethod` has an attribute-read IC and saves the callable and optional
receiver. Each `CallMethod*` instruction uses the corresponding call IC
and the same argument adapters as plain calls. Functions stored in
instance or module slots use only their explicit arguments. See
[direct method calls](call-argument-temporaries-and-lazy-tracebacks.md#direct-method-calls).

For an expanded attribute call:

```python
def caller(obj, args, kwargs):
    return obj.m(*args, **kwargs)
```

codegen saves the method pair in `r0` and `r1`, then builds the tuple and
dict in `r2` and `r3`. The call reads those four registers.

```text
Mov r0, p0
LoadMethod r0, c[0], read_ic[0], r0
Mov r2, p1
Ldar p2
BuildCallKeywords r0, r3
ToExactTuple r2
Star2
CallMethodExpanded {r0..r1}, containers=r2, expanded_call_cache[0]
Return
```

Expanded methods pass an `ExpandedCallPositionalArguments` view containing the
tuple and optional self prefix. `not_present` means no prefix, keeping `None` a
valid receiver. The binder sees the total count, including self; application
indexes the view without allocating a prepended tuple. If only self is consumed,
the original tuple can become the varargs suffix. If `*args` includes self, application packs
a new tuple.

Ordinary instance calls look up `__call__` on the type MRO. A plain Function is
cached by instance shape and the type's MRO shape-and-contents validity cell.
The cache records the receiver binding, and each invocation supplies its own
instance. The binder takes it as a separate positional source or as the
expanded positional prefix.

When the guarded resolver cannot select a target, the generic path binds
descriptor-backed `__call__` and follows the resolved value through ordinary
call-target lookup. This path applies to positional, explicit-keyword, and
expanded calls, including calls through a pair saved by `LoadMethod`.

Eligible class calls resolve to constructor thunks through the shared callable
resolver. Thunks mirror the selected `__init__` or `__new__` signature with
`self`/`cls` removed, shifting keyword remaps and rebuilding default metadata.
Binding happens at the public class-call boundary. The thunk receives normalized
parameters and forwards them through `CallPrepared` without binding
keywords again. See [Constructor Thunks](constructor-thunks.md) for
allocation and constructor-selection policy.

Managed expansion helpers use ordinary callee-owned frames below the fixed
caller extent. Helpers return through the
ordinary accumulator convention or propagate exceptions through normal
unwinding. Sources, builders, destinations, and iterator state remain rooted
in managed registers/helper locals across callbacks.

The expanded-call handler publishes the caller's live frame frontier. The resolved
Function and optional receiver remain live while packing `*args` and `**kwargs`.
Keyword matching and dictionary insertion use exact strings and execute no
Python callbacks. Mapping preparation can still reenter the interpreter.

Expanded calls currently resume in the interpreter from JIT code. Bytecode
metadata describes transport inputs and accumulator results for safe fallback;
there is no specialized expanded-call JIT lowering or separate continuation
protocol.

## Compatibility boundaries

These are existing behavior boundaries, not unfinished expanded-call stages:

- Keyword preparation normalizes string-subclass keys by contents. Named
  binding and collector insertion use those normalized names without
  invoking subclass callbacks.
- Generic mapping error translation is limited to the direct `source.keys()`
  call. Later callback exceptions retain their original types.
- Binding `TypeError` messages remain generic in several paths.
- Native-to-managed keyword-call APIs remain separate work.

## Implementation map

| Area | Source |
|---|---|
| Signature/argument syntax and evaluation | [parser.cpp](../src/compiler/parser.cpp), [codegen.cpp](../src/compiler/codegen.cpp) |
| Signature and IC representation | [code_object.h](../src/bytecode/code_object.h), [function.h](../src/object_model/function.h) |
| Native expanded binder, cache guards, application | [expanded_call.h](../src/runtime/expanded_call.h), [expanded_call.cpp](../src/runtime/expanded_call.cpp) |
| Call/helper dispatch and explicit-keyword binding | [interpreter.cpp](../src/runtime/interpreter.cpp) |
| Managed iteration/mapping helpers | [builtin_implementations.py](../src/bootstrap/builtin_implementations.py) |
| Dict merge and known-hash helper generation | [dict.cpp](../src/builtin_types/dict.cpp) |
| Constructor forwarding | [constructor_thunk.cpp](../src/object_model/constructor_thunk.cpp) |

Interpreter, parser, codegen, and JIT fallback tests cover these paths, including
callback mutation, error precedence, key identity, method binding, cache
ownership/invalidation, and reentrant calls. The `expanded_call_*.py` benchmarks
cover direct comparisons, positional/keyword/combined expansion, mixed
construction, collector reuse/leftovers, and expanded methods.
