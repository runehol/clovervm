# CloverLint

| Field | Value |
|---|---|
| Document type | Tooling design |
| Status | Stages 1–3 and 4a–4d implemented. Indirect call resolution and VM-wide validation remain open. |
| Implementation | C++20 and Clang LibTooling |
| First deliverable | Diagnose stale keys in all three native dictionary probes starting from `cl::run_interpreter` |

CloverLint checks whether native C++ code uses a managed reference after a
call that could have moved its referent. It infers which functions may reach
a safepoint and explains how each reported call reaches one. The analysis
runs independently of the normal CloverVM build and requires no VM changes.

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

One executable runs two analyses connected by a call graph. The driver
parses each translation unit once, records the call edges and serializes the
AST for files selected for diagnostics. It records the Clang declaration ID
of each function definition alongside its graph ID. The live AST is released
at the end of the translation unit.

Once global safepoint propagation finishes, the driver opens one saved AST
at a time. Reference validity selects potentially safepointing functions.
[Stage 5](#function-selection) will also select functions that may store
managed references. Clang deserializes the requested bodies and their
dependencies as needed. When LLVM provides Zstandard, CloverLint compresses each AST on
disk and decompresses the selected file into memory before opening it.
The saved ASTs are temporary and removed when the process
exits normally. The `--explain` and indirect call inventory paths only
need the initial parse and create no AST files.

```text
compile_commands.json
    │
    ├─ Pass 1   Extract call edges from reachable control-flow blocks
    │           Propagate safepoint effects from run_interpreter
    │
    └─ Pass 2   Load indexed definitions from serialized ASTs
                Check reference uses on their control-flow graphs
                Emit diagnostics with a witness path
```

All source lives under `tools/cloverlint/`.

| Files | Responsibility |
|---|---|
| `CMakeLists.txt`, `main.cpp` | Independent build, command line, compilation database and pass orchestration |
| `collect_calls.h/.cpp` | Function discovery, direct calls and indirect call inventory |
| `function_cfg.h/.cpp` | Reachable blocks, evaluated statements and call sites shared by both passes |
| `call_graph.h/.cpp` | Function identities, source locations and direct call edges |
| `safepoint_analysis.h/.cpp` | Reverse reachability and witness paths |
| `clover_types.h/.cpp` | Recognition of managed snapshots, immediate values and root accessors |
| `stale_value_analysis.h/.cpp` | Control-flow analysis and diagnostics |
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
that may reach a safepoint. Implicit destructor calls remain outside this
analysis.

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

### Safepoint propagation

Seed the analysis with the declaration of
[`cl::run_interpreter`](../../src/runtime/interpreter.h). Traverse incoming
edges until no new callers are discovered. Record the edge that first
established each caller's effect so diagnostics can reconstruct a finite
path even through recursive call graphs.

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

A local snapshot is stable only if every incoming path proves it. Recognize
immediate factories, VM immortal allocation and interning, and the fixed
sys module and imported modules dictionary. A replaceable VM slot, an
arbitrary root reload or a field of an immortal object gives no such proof.
Only the result is stable. Calls, arguments and receivers still undergo
the usual safepoint checks.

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

## Generational write barriers (proposed)

**Diagnose a mutator store to a traced heap slot if an unremembered old
owner and a young child can coincide.** A direct assignment is valid when
CloverLint can exclude that combination. Scalar fields and stack-local
wrappers create no heap edge. An alias into traced storage can create one.

The owner is the object whose scanner visits the destination slot. The
[generational collector](../../doc/generational-copying-gc.md#generational-barriers-and-minor-collection)
scans remembered owners during a minor collection. One record covers all
of that owner's traced slots until the collector clears the record.

### Mutator API

Use an inline C++20 template for an ordinary field store. Overload it for
[`Member<T>`](../../src/object_model/member.h) and
[`MemberHeapPtr<T>`](../../src/object_model/heap_ptr.h). Pass a pointer
to the member so the helper derives the slot from the owner it checks.
The class can form a pointer to its private field without granting the
helper friendship.

```cpp
enum class BarrierStrategy { OwnerFirst, ChildFirst, OwnerOnly };

// Illustrative tagged overload. The pointer overload takes T * as the child.
template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst,
          class Owner, class T>
inline void barrier_store(ThreadState *thread, Owner *owner,
                          Member<T> Owner::*field,
                          std::type_identity_t<T> value)
{
    ensure_write_barrier<strategy>(thread, owner, value);
    owner->*field = value;
}
```

Evaluate the child once. Convert it to the slot's type before checking it.
The barrier and assignment must neither safepoint nor re-enter the VM.
Keep the usual argument-evaluation and stale-reference checks at the call
site. A barrier cannot repair an already stale argument.

```cpp
barrier_store(thread, this, &Object::name_, name);
barrier_store<BarrierStrategy::ChildFirst>(thread, this, &Object::next_, next);

// Several stores of the same child.
ensure_write_barrier(thread, this, a);
first_ = a;
second_ = a;

// Several different children, with no intervening safepoint.
ensure_write_barrier(thread, backing);
for(size_t i = 0; i < count; ++i)
    elements[i] = values[i];
```

### Strategies and ordering

Select the strategy with `if constexpr` in the shared pre-store helper.
The two-argument overload `ensure_write_barrier(thread, owner)` performs
the owner-only check. The child-taking overload and `barrier_store` default
to `OwnerFirst`. All strategies use the same recording operation.

| Strategy | Fast exit | Guarantee on return |
|---|---|---|
| `OwnerFirst` | Skip child decoding if the owner is young or already remembered. Otherwise skip inline, null and old children. | This owner and child are safe together. |
| `ChildFirst` | Skip the owner check for an inline, null or old child. Otherwise check the owner. | Same pair guarantee. |
| `OwnerOnly` | Skip young and already remembered owners. Never inspect the child. | Any child is safe for this owner. |

Choose the check order from measured workloads. `OwnerOnly` can trade
extra remembered-set scanning for fewer checks. It requires no assumption
about the child's age. When recording is necessary, the owner is exactly
`Old`. Call `record_unremembered_owner` once to append it and transition
it to `OldRemembered`.

The existing [`RememberedSet::record_store`](../../src/gc/remembered_set.h)
has an **after-store** contract. Keep that ordering distinct. The proposed
helpers establish safety **before** writing. A later call to `record_store`
does not by itself justify an earlier unchecked write.

### Function selection

During the existing Pass 1 walk of reachable CFG blocks, record three
facts alongside each indexed definition. Does it form a managed value,
form a heap object pointer, or access a traced slot? Include implicit
operations such as aggregate copies. Treat bulk writes that could touch
traced storage as candidate slot accesses even when the destination type
has been erased. When uncertain, include the function.

Pass 2 loads the union of definitions selected by the enabled analyses.
Skip a serialized translation unit only if no analysis selects a body in
it. Share the loaded body and `FunctionCFG` when both analyses apply.

| Analysis | Selection rule |
|---|---|
| Reference validity | The function may reach a safepoint. |
| Write barriers | Any of the three Pass 1 facts holds, regardless of safepoint reachability. |

A leaf setter can create an old-to-young edge without calling Python.
Selection only determines which bodies to inspect. A diagnostic still
requires a store to a traced slot.

### CloverLint analysis

Run a separate forward fixed-point analysis over `FunctionCFG`, sharing
the call graph's safepoint summaries with reference validity.

Track a set of possible states per value identity and a set of guaranteed
safe (owner, child) pairs. At each traced store, warn when all three hold.

1. The owner may be `Old` (unremembered).
2. The child may be `Young`.
3. No fact excludes that pairing on the current path.

Seed facts from the allocation route and representation.

| Source | Possible states |
|---|---|
| Null, SMI or another inline value | `Immediate` |
| Fresh nursery allocation through [`ThreadState`](../../src/runtime/thread_state.h) | `Young` |
| Fresh stable or immortal allocation | `Old` |
| Existing object known to reside in stable storage | `Old`, `OldRemembered` |
| Unknown parameter, result or field load | All type-permitted states, including `Immediate` for nullable or tagged values |

An immortal object can own a young edge. Its address stability says
nothing about its fields. Refine states on generation tests. Copies and
identity-preserving conversions share facts. Reassignment rebinds the
destination while other copies retain the original identity. Invalidate
bindings that an unknown write through an alias could replace.

- **Owner-only check.** Replace `Old` with `OldRemembered`, preserving
  other states. Every alias of the owner benefits.
- **Conditional check.** Record the safe pair. If `Old` and `Young` can
  coincide, add `OldRemembered` to the owner's possibilities. Retain
  `Old` when the child might be non-young. A definitely young child
  establishes the owner-wide guarantee. After a check for `a`, a store
  of `b` still needs proof unless it denotes the same child or the owner
  is already safe for every child.
- **Combined store.** Apply the selected check and then validate the
  store against the same owner and converted child. Recognize explicit
  helper contracts. Do not infer effects from arbitrary function names.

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
direction. Discard pair guarantees across the call. Apply the updated
states to every alias and to reloads from roots holding the same object.
If the call may replace the rooted value, use the possible states of the
replacement too. Reference validity checks stale snapshots independently.

For example, a fresh nursery owner can receive a young child directly.
After a safepointing call, reloading that owner from a root restores a
valid reference. Storing a newly allocated young child now needs a barrier
unless another fact excludes an unremembered old owner.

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

Report missing translation units, unresolved calls and unsupported constructs
separately. A clean run covers only the paths and types analyzed.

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

Pass 1 reads the entire database to find definitions across translation
units. File arguments select translation units for Pass 2. Warnings include
an invalidating call site and its path to the VM entry point. To inspect a
shortest path without running Pass 2, supply a qualified function name with
`--explain`. Overloads have distinct graph identities and share a display name.

```sh
build-cloverlint/clover-lint -p build-debug \
    --explain=cl::Dict::find_entry_index_for_general_lookup src/builtin_types/dict.cpp
```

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

The analysis follows direct calls in non-system function bodies. Indirect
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
and runs again without the interpreter seed. GoogleTest is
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
- [ ] Model indirect calls that can lead from native code back into Python.
- [ ] Run across the VM and assess missed hazards and false positives.

### 5. Write barriers

Follow the [proposed store contract](#generational-write-barriers-proposed).

- [ ] 5a. Index store candidates and check direct traced field stores,
      including initialization and copy assignment. Test a translation
      unit with only leaf setters, allocation provenance, scalar fields
      and stack-local wrappers.
- [ ] 5b. Model both barrier effects and all three strategies. Test wrong
      owners, different children, definitely young children, aliases,
      reassignment, branch joins, loops and root reloads across calls.
      Cover promotion followed by mutation and cleared remembered records.
- [ ] 5c. Recognize reviewed wrapper contracts. Verify that an unknown
      helper cannot establish a guarantee.
- [ ] 5d. Follow [list](../../src/builtin_types/list.h) stores through
      [`ValueArray<Value>`](../../src/object_model/vm_array.h) into the
      [traced backing span](../../src/object_model/vm_array_backing.h).
      Check aliased writes, append and bulk copies. During growth the
      backing owns the copied elements and the list owns the backing
      pointer. Prove safety separately for both destinations.

### 6. Continuous verification

- [ ] Preserve confirmed hazards as regression fixtures.
- [ ] Add optional build integration and introduce CI enforcement once
      coverage and diagnostic quality are understood.
