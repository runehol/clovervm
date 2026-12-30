# CloverLint

| Field | Value |
|---|---|
| Document type | Tooling design |
| Status | Standalone reference validity, write-barrier, scanner coverage and allocation-loop checks implemented. CI integration remains open. |
| Implementation | C++20 and Clang LibTooling |
| First deliverable | Diagnose stale keys in all three native dictionary probes starting from `cl::run_interpreter` |

CloverLint checks native C++ code for stale references across safepoints,
missing generational write barriers on traced heap stores and repeated
managed allocations without explicit polls. These three checks
share the initial call graph and can [run independently](#build-and-invocation).
The store analysis models the allocator and barrier contracts before
minor collections are enabled.

## The first bug to find

The [native dictionary probes](../../src/builtin_types/dict.cpp) originally
received a `Value key` by value. Their callers rooted the key, but each
probe held a snapshot. Consider a lookup for a NaN that collides with another key.

1. The probe compares the first candidate with the lookup key. The candidate's
   Python `__eq__` runs, a collection moves the NaN, and equality returns false.
2. The collector updates the caller's root and the dictionary entry. The
   probe's local copy still contains the old address.
3. On the next iteration, the identity check reads that stale copy. Identity
   matters here because a NaN compares unequal even to itself.

The use appears **before** the invalidating call in source order. Detecting
it requires following the loop backedge. The analyzer must find this hazard
while Float is still allocated at stable addresses so we can audit a layout
before enabling movement.

## Architecture

One executable runs three flow analyses connected by a call graph. The driver
parses each translation unit once, records the call edges and serializes the
AST for files selected for diagnostics. It records the Clang declaration ID
of each function definition alongside its graph ID. The live AST is released
at the end of the translation unit.

Once global call effects have propagated, the driver opens one saved AST
at a time. Reference validity selects potentially safepointing functions.
[Stage 5](#function-selection) also selects functions that may store
managed references. Allocation-loop analysis selects potential loops in
functions that may allocate. Clang deserializes the requested bodies and their
dependencies as needed. When LLVM provides Zstandard, CloverLint compresses each AST on
disk and decompresses the selected file into memory before opening it.
The saved ASTs are temporary and removed when the process
exits normally. The `--explain` and indirect call inventory paths only
need the initial parse and create no AST files.

```text
compile_commands.json
    │
    ├─ Pass 1   Index reachable calls, candidate stores and possible loops
    │           Propagate safepoint and allocation effects separately
    │
    └─ Pass 2   Load selected definitions from serialized ASTs
                Check reference validity, traced stores and allocation loops
```

All source lives under `tools/cloverlint/`.

| Files | Responsibility |
|---|---|
| `CMakeLists.txt`, `main.cpp` | Independent build, command line, compilation database and pass orchestration |
| `collect_calls.h/.cpp` | Function discovery, direct calls and indirect call inventory |
| `function_cfg.h/.cpp` | Reachable blocks, evaluated statements and call sites shared by both passes |
| `call_graph.h/.cpp` | Direct calls, reverse reachability and witness paths |
| `safepoint_analysis.h/.cpp` | Safepoint seeds |
| `allocation_loop_analysis.h/.cpp` | Managed allocation seeds and cycles without a poll |
| `clover_types.h/.cpp` | Recognition of managed snapshots, immediate values and root accessors |
| `stale_value_analysis.h/.cpp` | Reference validity and stale-use diagnostics |
| `stable_uses.h` | Shared checks for local bindings exposed to unmodeled writes |
| `pointer_provenance.h` | Shared address traversal for lvalues and pointers |
| `write_barrier_analysis.h/.cpp` | Store candidates, generation sets, barrier effects and traced destinations |
| `tests/` | Positive and negative fixtures, including cross-translation-unit calls |

### Pass 1 — Call graph

Use Clang AST traversal to discover definitions, including instantiated
templates and lambda call operators. Build a CFG for each definition,
including constructor initializers. Walk successors from the entry block
and record direct calls and constructor expressions in reachable blocks.
Record an edge even when only the callee declaration is visible in the
current translation unit.

Clang can emit CFG elements for unevaluated operands such as the argument
of `noexcept`. Filter those elements before collecting edges, computing
reference freshness or diagnosing reads. Reuse the CFG for all analyses
of that function within the pass. Pass 2 rebuilds it only for functions
selected by at least one enabled check. Implicit destructor calls remain
outside this analysis.

```cpp
struct CallEdge
{
    FunctionId caller;
    FunctionId callee;
    SourceLocation location;
};

class CallGraph
{
public:
    FunctionId add_function(std::string identity, std::string name);
    void add_call(CallEdge edge);
    std::span<const CallEdge> callers(FunctionId function) const;
};
```

Use mangled names to distinguish overloads and join declarations to
definitions across translation units. Include translation-unit identity for
internal linkage. The graph owns its identifiers and source coordinates.
Clang declaration pointers and source-manager offsets expire with the AST.

### Allocation loops

The advisory `allocation-loops` check computes direct call reachability
to `cl::YoungBumpAllocator::allocate` and `cl::StableHeap::allocate`.
It shares the reverse traversal with safepoint analysis, keeping the
two sets of seeds and witnesses independent. Pass 1 records possible
loops, including jumps. This check selects only definitions with both
a loop candidate and a path to managed allocation for Pass 2.

Start with reachable CFG blocks. Cut blocks containing a direct call to
`cl::ThreadState::poll_safepoint`. Every cycle through such a block polls.
Connect a synthetic entry to every remaining block so that loops following
a poll are still checked. Report each allocation-capable call in a strongly
connected component with a cycle, including a self-loop. The note gives
one shortest allocation path. Neither reading the request flag nor calling
a helper that may safepoint proves coverage.

A warning calls for review of the repeatable path and its allocation
bound. Fixed trip counts, conditional periodic polls, helpers that always
poll and allocations reachable only on a callee's error return can produce
warnings. A local allocation followed by an unconditional return cannot
repeat. Indirect calls, recursion without a local cycle and the size of
a single allocation are outside this check.

### Safepoint propagation

The analysis starts from [`cl::run_interpreter`](../../src/runtime/interpreter.h)
and [`cl::ThreadState::poll_safepoint`](../../src/runtime/thread_state.h).
Reading the pending flag alone cannot collect. Traverse incoming
edges until no new callers are discovered. Record the edge that first
established each caller's effect so diagnostics can reconstruct a finite
path even through recursive call graphs.

**Implemented for stores and proposed for reference validity.** Every evaluated indirect call may
safepoint unless an explicit, reviewed contract proves that every possible
target at that site is safe. This includes function pointers, calls
through member pointers and virtual dispatch. Inventory filters only
control reporting and grant no exemptions.

Record the call site as a safepoint in its enclosing function and propagate
the effect to callers through the existing graph. End the diagnostic path
at the indirect call when the target is unknown. Reference validity still
uses direct reachability from these seeds. The write-barrier analysis applies the
[ordinary safepoint transfer](#effects-of-a-safepointing-call), including
loss of pair guarantees. Even an owner with a stable address can lose its
remembered record.

Both passes skip direct call edges to functions Clang identifies as
`[[noreturn]]`. A safepoint during fatal error reporting cannot invalidate
a snapshot on the caller's successful return path. Still analyze the
callee's body and the expressions that evaluate its arguments.

```cpp
class SafepointAnalysis
{
public:
    explicit SafepointAnalysis(const CallGraph &graph);
    bool may_safepoint(FunctionId function) const;
    std::vector<CallEdge> explain(FunctionId function) const;
};
```

For the first deliverable,
[`dict.cpp`](../../src/builtin_types/dict.cpp) and
[`thread_state.cpp`](../../src/runtime/thread_state.cpp) supply the required
definitions. The expected witness for one probe is

```text
Dict::find_entry_index_for_general_lookup
  → ThreadState::test_equal
  → ThreadState::call_clovervm_function
  → ThreadState::call_clovervm_function_with_args
  → ThreadState::call_value_positional
  → ThreadState::call_value_with_positional_arguments
  → cl::run_interpreter
```

Only the final function is configured. Equality, hashing and dictionary
operations must acquire their effects through ordinary call edges.

### Trusted writebacks

A safepointing call invalidates every live snapshot by default. A small
table in [stale_value_analysis.cpp](stale_value_analysis.cpp) identifies
interpreter operations that keep particular slots valid across re-entry.
The call still reaches a safepoint. Its arguments, other locals and copies
of the preserved slots are checked normally. An already stale input stays
stale.

For example, `with_interpreter_reentry` roots `code_object` and
`accumulator` and reloads both after the callback. The operator walk
instead passes two references inside `OperatorCallbackFrame`. Its
implementation updates the corresponding fields in `OperatorWalkCallbacks`.
Only the named slots are trusted.

`enter_exact_property_fget` and the positional and keyword variants of
`enter_generic_call` for functions and methods preserve both `code_object`
and `accumulator`. Slow resolution reloads both before propagating an
error. Cache setup failures leave both slots intact. Successful frame
entry assigns both in `invoke_function_at_new_fp`. Each of the four
template specializations is listed separately so new variants need review.

Contracts require a unique declaration family for the qualified name and
arity. Overloads of the same arity disable preservation. We also check
the names and types of preserved parameters or fields. A slot must
resolve to a single binding in that contract. Review the normal and
exceptional returns before adding an entry. Changes to a listed
function's implementation require checking its contract again. CloverLint
does not verify these promises.

Interprocedural analysis stops at safepoint reachability. An unlisted
helper that repairs its arguments can cause extra warnings. A helper that
copies a stale value without reaching a safepoint can leave a subsequent
use of the destination undiagnosed. Local assignments and reloads still
use the CFG.

### Pass 2 — Reference validity

Use Clang's control-flow graph to track snapshots at each program point.
Follow the [native rooting contract](../../doc/native-rooting-policies.md).

| Expression or type | Interpretation |
|---|---|
| `Value`, `TValue<Float>` | Potentially movable snapshot |
| `TValue<SMI>` | Immediate, unaffected by collection |
| `StackRoot<T>`, `RegisteredRoot<T>` | Owner of a writable GC-visible slot |
| `Borrowed<T>` | View valid while its owner keeps the slot live and visible |
| `.value()`, `.raw_value()`, `.extract()` on a live handle | Fresh snapshot at the point of the read |
| `this` in methods of `cl::HeapObject` and its subclasses | Potentially movable snapshot on entry |
| Raw pointers to `cl::HeapObject` and subclasses, including const pointees | Potentially movable snapshots |
| Pointers and references into managed objects or array backing storage | Addresses that may become stale at a safepoint |
| `Member<T>` | Later coverage of fields whose access depends on a valid owner |

Direct calls to the inline `cl::Value` factories `from_smi`, `True`, `False`,
`None`, `NotImplemented`, `Ellipsis` and `not_present` produce non-moving
arguments. Their subexpressions still participate in safepoint checks.

Start with valid parameters. A potentially safepointing call invalidates
existing movable snapshots on paths that continue after the call. Evaluate
the call arguments before applying that effect. A copy inherits its source's
state. Resolve a local field through the same storage on both sides of an
assignment. For example, if `alias` refers to `record`, copying
`alias.key` to itself preserves any warning on `record.key`. Reading
untracked storage cannot clear an existing warning. Reloading from a live
root replaces a stale snapshot with a valid one.

Track raw heap pointer parameters and automatic locals by their resolved type,
including `auto *`. Direct copies inherit the source witness, including copies
of `this`. Assigning `nullptr` drops the snapshot. Reassigning from a live
heap root or borrowed view with `.get()` establishes a fresh snapshot.

For heap objects, track both explicit uses of `this` and implicit uses through
field access or method calls. Rooting the receiver preserves a way to reload
it. Only the reloaded pointer is fresh after a safepoint. The original
`this` remains potentially stale, even when the current collector keeps
that type stationary.

Track interior addresses through field access, indexing, address-of,
dereference, direct copies and pointer offsets. A write through an interior
reference uses its address. Reassigning a pointer replaces its origin.
After a safepoint, recompute the address from a freshly loaded owner.

For [VM arrays](../../src/object_model/vm_array.h), distinguish the storage
from the element value. `RawArray::operator[]` returns a reference into the
backing object. `ValueArray::operator[]` returns a copy, even when a local
`const auto &` extends the temporary's lifetime. Both arrays expose backing
storage through `data()`, `begin()` and `end()`.

Track each direct snapshot field of a local record or by-value parameter
using the variable declaration and field declaration together. A whole
record copy preserves the individual witnesses. An assignment from an
unknown record source preserves existing stale fields. Reloading `entry.key`
refreshes only that field. A stale `entry.value` remains stale and
`entry.hash` is an immediate `TValue<SMI>`. Report the stale field at its
direct use. Braced and parenthesized aggregates share the same field
mapping for reference bindings and snapshot reads. Earlier clauses retain
invalidation from later safepoints even though the
CFG records the declaration or assignment after the whole list. The same
rule applies when assigning through a local record reference. Nested
records and field accesses inside called methods remain outside this analysis.

At a join, a snapshot is potentially stale if it is stale on any reachable
incoming path. Iterate to a fixed point over loop backedges, including
retries and `continue`. Keep an invalidating call site for the diagnostic.
Handle the GNU statement expression in [`CL_TRY`](../../src/util/result.h)
so the successful path carries the effect and the failure path exits.

```cpp
StackRoot<Value> root(thread, value);
Value before = root.value();
CL_TRY(thread->test_equal(candidate.value(), before));
use(before);       // Potentially stale
use(root.value()); // Reloaded after re-entry
```

The initial analysis assumes valid handle lifetimes. Proving that a borrowed
slot remains registered throughout its use is a separate problem.

### Lambda captures

At the lambda call operator's CFG entry, track captured snapshots by the
variable declarations used in the body. Both by-value and by-reference
captures begin fresh and follow the usual invalidation and reload rules
inside that CFG. This analysis does not connect the captured state to the
enclosing function at closure creation or invocation.

### Snapshots inside a call expression

A temporary can become stale without ever being assigned to a variable.
Check the result of each argument against safepoints in the other arguments
of the same call. Since C++17, ordinary argument evaluations are
[indeterminately sequenced](https://eel.is/c++draft/expr.call). Either
argument can finish first. The order Clang chose for a particular CFG
therefore cannot rule out a hazard. Apply the same check to parenthesized
constructor arguments. For braced initialization, only an earlier argument
can be invalidated by a later one.

For a member call the receiver is evaluated first. Check a temporary
receiver, including a pointer extracted from a handle, against safepoints
in its arguments. Apply the same rule to `ptr->method(...)` and
`(*ptr).method(...)`.

```cpp
consume(root.value(), call_python());       // Either argument can run first
consume(call_python(), root.value());       // Same hazard
root.extract()->consume(call_python());     // Receiver runs first

auto result = call_python();                // Returns an immediate
consume(root.value(), result);              // Fresh snapshot
root.extract()->consume(result);            // Fresh receiver
```

The outer call's own effect starts after argument evaluation. A fresh
return value does not span the call that produced it. Passing a live
borrowed view keeps the slot accessible throughout evaluation.

### Non-moving results

A local snapshot is stable only if every incoming path proves it. The
current implementation recognizes immediate factories, VM immortal
allocation and interning, and the fixed sys module and imported modules
dictionary. A replaceable VM slot, an
arbitrary root reload or a field of an immortal object gives no such proof.
Only the result is stable. Calls, arguments and receivers still undergo
the usual safepoint checks.

When adopting the [bootstrap policy](../../doc/generational-write-barriers.md#vm-bootstrap),
remove the stability assumptions for `sys_module()` and `imported_modules()`
and retire the generic immortal factory entries. A persistent VM root keeps
its referent alive but a full collection can move it. Check snapshots across
the post-bootstrap collection accordingly. Keep the guarantee for canonical
interned results.

Carry this fact through copies and known identity conversions. Intersect
facts at joins, replace them on assignment and withhold them from locals
exposed to indirect writes. Use clang-tidy's read-only reference filter
to identify potential writes. Exclude unevaluated uses and writes to a
lambda's private copy. Capture initializers and reference captures still
count. The CFG handles standalone assignments with or without braces.
A reference to an assignment result can still change the destination
later. A conditional needs two stable alternatives.
A free function with just one direct return of a trusted factory result
inherits that guarantee. For sibling arguments, a local written in the
same call cannot rely on its final value. Stability does not imply
lifetime beyond the owning VM.

## Generational write barriers

**Diagnose a mutator store to a traced heap slot if an unremembered old
owner and a young child can coincide.** A direct assignment is valid when
CloverLint can exclude that combination. Scalar fields and stack-local
wrappers create no heap edge. An alias into traced storage can create one.

The [generational write barrier contract](../../doc/generational-write-barriers.md)
defines ownership, allocation guarantees and the effects of each helper.
CloverLint checks those guarantees independently of reference validity.

CloverLint assumes mutators preserve the
[allocation metadata invariant](../../doc/generational-write-barriers.md#allocation-metadata-and-relocation).
Collector relocation and destination header repair are outside this
analysis. Copies of payload fields into traced slots remain subject to
the store check.

### Function selection

During the existing Pass 1 walk of reachable CFG blocks, record three
facts alongside each indexed definition. Does it form a managed value,
form a heap object pointer, or access a traced slot? Include implicit
operations such as aggregate copies. Treat bulk writes that could touch
traced storage as candidate slot accesses even when the destination type
has been erased. When uncertain, include the function.

Pass 2 loads the union of definitions selected by the enabled analyses.
Skip a serialized translation unit only if no analysis selects a body in
it. Share the loaded body and `FunctionCFG` when multiple analyses apply.

| Analysis | Selection rule |
|---|---|
| Reference validity | The function may reach a safepoint. |
| Allocation loops | The function may allocate and contains a possible loop. |
| Write barriers | Any of the three Pass 1 facts holds, regardless of safepoint reachability. |

A leaf setter can create an old-to-young edge without calling Python.
Selection only determines which bodies to inspect. A diagnostic still
requires a store to a traced slot.

Stage 5a checks direct assignments to `Member` and `MemberHeapPtr` fields,
including wrapper copies. The constructor's own initialization is private.
Stores through another receiver during construction still need proof.
The check recognizes the six ordinary allocation factories on
[`ThreadState`](../../src/runtime/thread_state.h) and the namespace wrappers
`cl::make_internal_raw` and `cl::make_object_value`. Movable types use the
nursery. Unknown placement allows both routes. A missing trait on a known
heap class uses the allocator default. Unknown concrete types get no such
guarantee.

Stage 5b.1 recognizes the two-argument `cl::ensure_write_barrier` on
`this` and tracked local pointers, including parameters. The guarantee
must hold on every incoming path. Rebinding the pointer replaces its
facts, and a possible safepoint can invalidate the guarantee.

Stage 5b.2 recognizes all three strategies on the standalone child-taking
overloads. A pair is keyed by the two checked bindings. Rebinding either
one drops that pair. At a join only pairs proved on every incoming path
survive. A possible safepoint clears all pairs.

For a direct `if (cl::needs_write_barrier(owner, child))`, the false
successor with a single predecessor proves only that exact pair safe.
The predicate must have signature `bool(HeapObject *, Value)`. An ignored
result, the true branch and a shared successor receive no such proof.
The same rebinding and safepoint rules apply as for other pair checks.

Stage 5b.3 recognizes the four-argument `cl::barrier_store` overloads. The instantiated
pointer-to-member type must tie the field to the owner and match the
converted child type. The call establishes the same guarantee as the
corresponding standalone check, using the fourth argument as the child.
General alias relationships and generation tests remain later work.

For the [embedded field overloads](../../doc/generational-write-barriers.md#embedded-fields),
recognize the exact five-argument `cl::barrier_store` signatures. The
second argument must be a `HeapObject *`. The third argument points to
the embedded type that declares the fourth argument's member. Check that
the fifth argument matches the converted payload of `Member<T>` or
`MemberHeapPtr<T>`. Apply the existing strategy to the second and fifth
arguments. Only the heap owner receives the guarantee. The debug assertion
checks physical containment, so CloverLint need not reconstruct a path
through nested structures. Unknown helpers establish no guarantee.

### Array storage provenance

[Address traversal](pointer_provenance.h) distinguishes the storage of
an lvalue from the address held in a pointer. The stale-value check
tracks invalidation along that path. The store check tracks the heap
owner of a traced destination.

For a direct assignment to a VM array's `backing` field, follow embedded
members to the containing heap object. Inside an array method, `this`
alone supplies no owner proof. Use the embedded helper contract above.

For elements, recognize managed array fields in heap types declaring
dynamic SMI or property-count spans. The static `ValueArray::storage_data`
overload supplies the backing explicitly. The check does not infer traced
storage from instance array accessors, bare `Value *` pointers or raw byte
storage.

Follow pointer copies, casts between pointers, address arithmetic,
indexing and pointer-to-member expressions (`.*` and `->*`). For a
single managed value, check the exact child against the backing owner.
A record constructed in traced storage by `std::construct_at` may install
multiple references, even when copied from one argument. Require
owner-wide safety for such records and for `memcpy` and `memmove` into
traced storage. Skip copies whose byte count is provably zero.

A join keeps a possible traced destination, losing the owner proof
when owners disagree. Rebinding the owner also loses the proof.
The [growth regression](tests/barrier_storage.cpp) checks element
initialization and publication independently, including a safepoint
that invalidates the fresh allocation guarantee.

### Property slots and extension handles

`Object::inline_slot_base()` and `InlineSlotObject::inline_slot_base()`
identify the receiver as the owner. For `OverflowSlots::slot_value_base()`,
the overflow object owns the slots. When the two paths join, the pointer
still reaches traced storage but loses its owner identity. Branch-local
barriers can therefore be insufficient to prove a shared store safe.

[Extension handle cursors](../../src/api/extension_handle.h) can point
into frame roots or heap chunks. Stores through these cursors are outside
the check's coverage.

### Generation and identity tracking

Run a separate forward fixed-point analysis over `FunctionCFG`, sharing
the call graph's safepoint summaries with reference validity.

Track a set of possible states per value identity and a set of guaranteed
safe (owner, child) pairs. At each traced store, warn when all three hold.

1. The owner may be `Old` (unremembered).
2. The child may be `Young`.
3. No fact excludes that pairing on the current path.

Seed facts from the allocation route and representation. Read
`may_initialize_young_references` from the concrete type using the
[allocator's default](../../doc/generational-write-barriers.md#ordinary-allocation-contract).

| Source | Possible states |
|---|---|
| Null, SMI or another inline value | `Immediate` |
| Fresh ordinary allocation, placement unknown, trait true | `Young`, `OldRemembered` |
| Fresh ordinary allocation, placement unknown, trait false | `Young`, `Old` |
| Fresh ordinary allocation proven to use nursery storage | `Young` |
| Fresh ordinary allocation proven stable, trait true | `OldRemembered` |
| Fresh ordinary allocation proven stable, trait false | `Old` |
| Canonical interned result | `Old` or `OldRemembered` |
| Existing object known to reside in stable storage | `Old`, `OldRemembered` |
| Unknown parameter, result or field load | All type-permitted states, including `Immediate` for nullable or tagged values |

Apply these allocation facts only to recognized fresh results. With the default
trait, both placements permit direct initialization until a possible
safepoint. With the exemption, retain `Old` whenever stable placement is
possible. Check subsequent writes even when the caller is still initializing
the object. If the concrete type is unknown, union the possible outcomes.

When the fresh result is itself stored as a child, check the destination
independently. If nursery placement is possible, the child may be young.
A conditional barrier for that child proves only the pair safe unless a
separate fact establishes `Young`.

Assigning `as.ptr` on a local `Value` replaces its generation facts with
those of the assigned pointer. The barrier check recognizes immediate
factories, immortal allocation and interning. It makes no generation
assumption about `sys_module()` or `imported_modules()`. The
[reference validity check](#non-moving-results) tracks their stability
separately.

An immortal object can own a young edge. Its address stability says
nothing about its fields. Copies can carry generation facts, but a
subsequent barrier only proves safety for the checked bindings.
Reassignment invalidates pairs involving the rebound variable. Bindings
exposed to unmodeled writes lose their proofs. General alias equivalence,
generation-test refinement and tracking identities through root reloads
remain deferred.

### Barrier effects

Map the [pre-store helpers](../../doc/generational-write-barriers.md#strategies-and-ordering)
to the following effects.

- **Owner-only check.** Replace `Old` with `OldRemembered`, preserving
  other states for the checked owner.
- **Conditional check.** Record the safe pair. If `Old` and `Young` can
  coincide, add `OldRemembered` to the owner's possibilities. Retain
  `Old` when the child might be non-young. A definitely young child
  establishes the owner-wide guarantee. After a check for `a`, a store
  of `b` still needs proof unless it denotes the same child or the owner
  is already safe for every child.
- **Combined store.** Apply the selected check and then validate the
  store against the same owner and converted child. Recognize explicit
  helper contracts. Do not infer effects from arbitrary function names.

Update only the checked binding. Another binding may alias the same
object, but its existing `Old` possibility already requires a barrier.
Adding `OldRemembered` alongside `Old` would leave that obligation
unchanged. A possible alias inherits neither an owner-wide guarantee
nor a safe pair.

At joins, union possible states and intersect guaranteed pairs after
matching identities on incoming edges. Iterate loop backedges to a fixed
point. A new allocation on the next iteration must not inherit a previous
object's guarantee merely because both came from the same source line.

### Effects of a safepointing call

A minor collection promotes young survivors to `Old` and clears remembered
records. A call that may safepoint can also skip collection or mutate an
object after promotion, making it `OldRemembered` before returning.

| State before the call | Possible states of the same identity on return |
|---|---|
| `Immediate` | `Immediate` |
| `Young` | `Young`, `Old`, `OldRemembered` |
| `Old` | `Old`, `OldRemembered` |
| `OldRemembered` | `Old`, `OldRemembered` |

For a set of incoming states, take the union of the corresponding rows.
An old object stays old, but its remembered status can change in either
direction. Discard pair guarantees and update tracked local generation
facts across the call. A root reload without a known identity starts
with the possibilities allowed by its type. Reference validity checks
stale snapshots independently.

With the default trait, an ordinary owner of unknown placement starts
in `{Young, OldRemembered}`.
After a possible safepoint its state is `{Young, Old, OldRemembered}`.
A nursery survivor may have been promoted and a stable owner may have lost
its remembered record. Even after reloading the owner from a root, a store
of a potentially young child needs a new proof.

## Diagnostics

Report the use, the invalidating call and the inferred path to the VM
boundary. This example shows the lookup loop before the borrowed-key fix.

```text
dict.cpp:2316: warning: potentially stale managed value 'key'
    if(entry.key == key)
                    ^~~
dict.cpp:2323: note: call may reach a safepoint here via cl::ThreadState::test_equal → … → cl::run_interpreter
    CL_TRY(thread->test_equal(candidate_key.value(), key));
```

Write-barrier warnings identify a field or traced element and explain
the possible old-to-young edge. A note can identify the safepoint that
lost an owner-wide guarantee. A leaf setter needs no invalidating call.
Header definitions and template instantiations can report the same source
location repeatedly. Keep the raw log when comparing specializations.

A clean scan only covers recognized destinations. In particular, the
analysis does not derive traced slots from arbitrary custom scanners such
as the descriptor-name visitor in [Shape](../../src/object_model/shape.h).

## Build and invocation

The optional tool uses LLVM and Clang development libraries, including
the clang-tidy headers and the `clangTidyUtils` CMake target.
For example, with Homebrew LLVM on macOS and a compilation database in
`build-debug/`, the intended commands from the repository root are

```sh
cmake -S tools/cloverlint -B build-cloverlint -G Ninja \
    -DCMAKE_PREFIX_PATH="$(brew --prefix llvm)"
ninja -C build-cloverlint
build-cloverlint/clover-lint -p build-debug
build-cloverlint/clover-lint -p build-debug src/builtin_types/dict.cpp
```

All four checks run by default. `--checks` accepts comma-separated names
or `*` globs. A leading `-` disables matches. Patterns apply from left to
right, including across repeated options. `--list-checks` shows the result
without a compilation database. The barrier check uses safepoint information
to model promotion. The safepoint listing is part of the stale-value check
and is available through `--explain`. Check selection and listing are separate
from the `--explain` and `--indirect-calls` modes.

```sh
build-cloverlint/clover-lint --list-checks
build-cloverlint/clover-lint -p build-debug --checks='-scanner-coverage'
build-cloverlint/clover-lint -p build-debug --checks='-*,write-barriers'
build-cloverlint/clover-lint -p build-debug --checks='-*,allocation-loops'
```

Pass 1 reads the entire database to find definitions across translation
units. File arguments select translation units for Pass 2. Stale-value warnings include
an invalidating call site and its path to the VM entry point. To inspect a
shortest path without running Pass 2, supply a qualified function name with
`--explain`. Overloads have distinct graph identities and share a display name.

```sh
build-cloverlint/clover-lint -p build-debug \
    --explain=cl::Dict::find_entry_index_for_general_lookup src/builtin_types/dict.cpp
```

### Scanner coverage

```sh
build-cloverlint/clover-lint -p build-debug --checks='-*,scanner-coverage'
```

This check parses the native layout descriptor translation unit
from the compilation database. It reads the constant-evaluated descriptors
from the registry and uses Clang's record layouts to check that each
reference-capable `Member<T>` or `MemberHeapPtr<T>` field, including inherited
fields, occupies an aligned cell inside its registered fixed strong span.
The summary reports how many registered layouts the check inspected.
File arguments select the flow analysis inputs. Scanner coverage always
reads the registry translation unit, which must be in the compilation database.
Dynamic spans, custom scanners, layouts with weak visitors, raw pointers,
and managed fields inside aggregate members are outside this check's coverage.

### Indirect call inventory

Run `--indirect-calls` to list the indirect calls skipped by the graph
visitor. This mode only parses the selected translation units, or the
entire database if no files are supplied. A parsing failure produces a
partial inventory with a nonzero exit status. It skips safepoint propagation
and stale reference analysis. It cannot be combined with `--explain`.

```sh
build-cloverlint/clover-lint -p build-debug --indirect-calls \
    src/runtime/operator_walk.cpp src/api/extension_api.cpp
```

Each tab-separated row gives the expansion location, enclosing function,
dispatch kind, target expression or declaration, and canonical signature.
Identical rows from repeated header visits and template instantiations
appear once. Different signatures at one site produce separate rows.
Non-system dependency headers can contribute rows. A direct call into a
callback wrapper appears only if the visitor reaches the indirect call
inside its implementation.

In `src/runtime/interpreter.cpp`, exclude calls through the
`DispatchTableEntry` signature (including JIT entry), `TrustedHandler` and
`NativeFunctionTarget`. Keep resolver calls and unrelated callbacks visible.
The inventory records gaps in coverage without assigning safepoint effects.

### Dictionary regression

For a focused run, use a compilation database containing just the commands
for `src/runtime/thread_state.cpp` and `src/builtin_types/dict.cpp`. This
pair produced two stale key warnings per probe, at the identity check and
the next equality call. Both control runs eliminated the warnings. One
removed the seed and the other passed borrowed keys and reloaded them in
the probes. The latter retained all three paths to the interpreter.
The current probes borrow both receiver and key and reload their local
snapshots after `test_equal`. Expect all three paths and no stale receiver
or key warnings in these probes. Removing either reload should bring back
warnings for that snapshot in each probe.

The current analysis follows direct calls in non-system bodies. Indirect
and virtual dispatch remain outside its coverage. Argument checks cover
ordinary calls and function objects. Overloaded operators with distinct
sequencing rules, arbitrary helper functions returning interior addresses
and general pointer aliases remain outside this check.

### Standalone tests

```sh
ninja -C build-cloverlint check
```

CTest runs GoogleTest cases against the graph and propagation code, then
exercises the executable on a separate two-file compilation database.
Fixtures cover overloads, internal linkage, lambda call operators, template
specializations, discarded branches and driver failures. The stale-value
fixture checks the line and kind of each warning, rejects extra warnings
and runs again without the interpreter seed. The barrier fixtures check
expected store locations and safepoint notes, reject extra warnings and
compare the separate checks against combined output. GoogleTest is
fetched when testing is enabled. Use `-DBUILD_TESTING=OFF` for a tool-only
build. CloverLint changes do not require the VM test suite.

## Implementation plan

Stages 1–3 form the first deliverable. Keep the production dictionary and
Float allocation policy unchanged while establishing the regression.

### 1. Tooling foundation

- [x] Build a standalone LibTooling executable and load the compilation database.
- [x] Parse the two initial translation units using their build flags.

### 2. Function colouring

- [x] Resolve direct calls across translation units, overloads and templates.
- [x] Infer the full witness above with `cl::run_interpreter` as the sole seed.
- [x] Verify propagation terminates on a recursive fixture.

### 3. Dictionary regression

- [x] Track tagged snapshots, immediates, roots and borrowed views through
      branches, loops and `CL_TRY`.
- [x] Detect temporary snapshots in both argument orders and in the receiver
      of a member call. Verify sequenced reloads and live views stay clean.
- [x] Diagnose `key` in `find_entry_slot_for_general_insert`,
      `find_entry_index_for_general_lookup` and `find_entry_slot_for_general_lookup`.
- [x] Verify that a fixture passing `live_key.borrow()` and reloading
      `key.value()` on each iteration passes. Caching that value before the
      loop must reproduce the warning.
- [x] Remove the seed in a control run and verify those diagnostics disappear.

### 4. Broader VM coverage

- [x] 4a. Track explicit and implicit uses of `this` on heap objects. Verify
      the three dictionary probes flag `entry_still_matches` after `test_equal`.
- [x] 4b. Track raw heap pointer parameters, locals and copies. Verify loop
      backedges expose stale pointers in `update_from_dict`, `from_tuple_keys`
      and `from_list_keys`.
- [x] 4c. Track pointers and references into managed fields and VM array
      storage. Distinguish element copies from references into the backing.
- [x] 4d. Track individual managed fields in local aggregate copies. Verify
      independent reloads, whole-record copies, branches and loop backedges.
- [x] 4e.1. Inventory indirect calls outside interpreter dispatch.
- [ ] 4e.2. Apply the [indirect call rule](#safepoint-propagation).
      Test a callback, a virtual call, propagation through a direct wrapper
      and a reviewed non-safepointing control. Verify that a callback can
      invalidate both a snapshot and an earlier owner-only check.
- [ ] Reassess VM stale-value diagnostics after enabling indirect calls for reference validity.

### 5. Write barriers

See [generational write barriers](#generational-write-barriers) for the
implemented checks and their assumptions.

- [x] 5a. Index store candidates independently of safepoint reachability.
      Check direct traced fields, fresh allocation and loss of safety at
      a possible collection, including indirect calls.
- [x] 5b. Model owner-wide and conditional checks and all three strategies.
      Test wrong owners, different children, young-child strengthening,
      reassignment, joins, loops and intervening safepoints.
- [x] 5d.1. Recognize embedded `barrier_store` overloads. Verify both slot
      types, nested structures, argument positions and lookalike helpers.
- [x] 5d.2–5d.4. Pass the containing owner through backing replacement in
      [ValueArray and RawArray](../../src/object_model/vm_array.h) and
      [WeakValidityCellArray](../../src/object_model/weak_validity_cell_array.h).
      Protect both destinations of a backing swap.
- [x] 5d.5. Check embedded backing assignments and writes through traced
      element pointers. Test the [two growth destinations](../../doc/generational-write-barriers.md#backing-storage-and-bulk-stores)
      independently in the [storage fixture](tests/barrier_storage.cpp).
- [x] 5d.6. Check member pointers, aggregate construction, `memcpy` and
      `memmove`. Exclude raw byte destinations and proven empty copies.
- [x] 5d.7. Model inline and overflow properties with conservative joins.
- [x] Compare the barrier-only VM scan with the previous 41 store sites.

At `fbc01112`, the write-barrier check reported 656 warnings at 44 distinct
source locations across 155 VM C++ translation units. All previous
locations remained. The three additions were handle allocation, inline
property initialization and the joined inline/overflow property store.
That historical scan included the since-retired handle cursor rule.

The scan excluded assembly inputs. For Clang 23 template deduction,
the compilation commands for `aarch64_assembler.cpp` and
`aarch64_cfg_emitter.cpp` selected a scan-only copy of
`aarch64_assembler.h` with dependent source register types wrapped in
`std::type_identity_t`. The runtime header was unchanged.

Deferred analysis includes general alias and root identity tracking,
generation tests, custom scanners and branch-specific guarantees after
different owners join. Helper effects use explicit contracts. Runtime
barrier insertion and collector policy remain separate work.

### 6. Continuous verification

- [ ] Preserve confirmed hazards as regression fixtures.
- [ ] Add optional build integration and introduce CI enforcement once
      coverage and diagnostic quality are understood.
