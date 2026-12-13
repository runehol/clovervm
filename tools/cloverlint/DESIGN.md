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
at a time and asks Clang for the definitions marked as potentially
safepointing. Clang deserializes the requested bodies and their dependencies
as needed. When LLVM provides Zstandard, CloverLint compresses each AST on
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
    bool preserves_freshness(FunctionId function, ParameterSlot parameter) const;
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

### Function effects and freshness across calls

The collection pass lowers reachable blocks in functions with managed
outputs to a transfer program. Local indices identify snapshots, field
initializers and call results. A call records the callee ID, the source
of each input and the storage bound to each writable parameter. The
program survives the translation unit without retaining any Clang nodes.

After computing safepoint reachability, solve two more fixed points.
Revisit callers when a callee summary changes. Merge all definitions of a
function across translation units.

1. Accumulate possible writes and escapes for each writable parameter
   and direct field. A reference retained by a constructor or returned
   to the caller can outlive a call. An opaque writable argument can be
   written or retained. An escaped slot cannot support a freshness proof.
2. Start with unknown results. Propagate each function's input dependencies
   forward until its block inputs stabilize. An empty dependency set
   denotes a fresh value. A copy inherits its source's dependencies, a
   root reload clears them, and a join unions them. An unknown source
   makes the joined value unknown. Export output and result dependencies
   at the exit, including pending-exception returns.

A reference or pointer to a record aliases storage. Returning its address
exposes the record's tracked fields even though the pointer expression is
a temporary. The analysis treats an escaping alias as a possible later
write, including after a reload.

A by-value argument has its own storage. Copy the input at its evaluation
point in the CFG. A later assignment to the source cannot change that copy.
Clang selects one argument order. For unordered arguments, withhold a
freshness proof if a sibling can write the source or reach a safepoint.
Use the converged callee effects for sibling calls. Braced constructor
arguments use their specified left-to-right order.

At call entry, substitute dependencies from the captured values and live
bindings together. A safepoint invalidates ordinary snapshots. A write replaces the
destination with the substituted value even when the callee cannot
safepoint. Multiple writable bindings to one slot are ambiguous. For
opaque by-value Value results, retain the safepoint-free prefix rule.

The diagnostic pass keeps write effects separate from safepoint edges.
A helper copying a stale input to a destination transfers the original
safepoint witness. Direct managed fields of a record returned by value
use the diagnostic pass's convention that a newly produced record is
valid at call completion. Nested record contents are outside the model.

### Aggregate writeback

A summary path starts at an explicit parameter or the implicit receiver.
It may select one direct field. Both passes resolve these paths to the same
caller storage. For example, a method assigning `tagged = v` through a
`Value &tagged` member writes the caller's original slot, even when the
method is const. A const wrapper protects ordinary contained fields.
Mutable fields and writable referents can still change.

Local record references follow their initializer. A trivial copy preserves
reference bindings and gives value fields independent storage. Replacing a
record invalidates the affected field facts. A trivial assignment used as
a statement discards its returned reference. When its result is consumed,
account for a possible escape. Whole-record escapes use the same field
resolver as individual reads and writes.

Both passes save the evaluated field initializer in a temporary until
the declaration consumes it. A later write to the source leaves the
temporary intact. A safepoint can invalidate it independently. At exit,
each output must derive from the same input or a fresh replacement,
subject to the accumulated call requirements.

A storage location is a variable or one of its fields. An unmodeled
writable binding to a record blocks freshness proofs for all of its
fields, including writes through reference members. A binding to a field
affects only that field. Locals, aggregate members, mutable captures and
pointer bindings share this rule. Value copies have independent storage.
Direct reference members whose writes resolve to a known slot retain
their precise binding. Nested writeback and indirect
calls are outside the writeback model.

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

Start with valid parameters. A potentially safepointing call invalidates
existing movable snapshots on paths that continue after the call. Evaluate
the call arguments before applying that effect. A copy inherits its source's
state. Reloading from a live slot replaces a stale snapshot with a valid one.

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
record copy preserves the individual witnesses. Reloading `entry.key`
refreshes only that field. A stale `entry.value` remains stale and
`entry.hash` is an immediate `TValue<SMI>`. Report the stale field at its
direct use. When a braced aggregate initializer can safepoint, fields
initialized by earlier clauses retain that invalidation even though the
CFG records the declaration after the whole list. Nested records and
field accesses inside called methods remain
outside this analysis.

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

The optional tool uses its own LLVM and Clang development installation.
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

**A mutator store to a traced heap slot must go through a barrier-aware
path.** Check the destination slot and its owning object independently of
safepoint reachability. A scalar write on a heap object creates no managed
edge. A write through an alias can create one.

- [ ] 5a. Once the barrier API is agreed, check direct stores to traced
      [`Member<T>`](../../src/object_model/member.h) and
      [`MemberHeapPtr<T>`](../../src/object_model/heap_ptr.h) fields. Diagnose
      bypasses and accept stores through the agreed API for that owner and
      slot. Test scalar fields and stack-local wrappers as negative cases.
- [ ] 5b. Follow [list](../../src/builtin_types/list.h) element stores through
      [`ValueArray<Value>`](../../src/object_model/vm_array.h) into the
      [traced backing span](../../src/object_model/vm_array_backing.h).
      Cover aliased writes, append and bulk copies during growth. Test that
      the barrier covers the destination range on the correct owner.

Growth creates two distinct obligations. The new `ValueArrayBacking` owns
the copied element slots. The list owns the slot receiving the new backing
pointer. A barrier for one store cannot justify the other.

### 6. Continuous verification

- [ ] Preserve confirmed hazards as regression fixtures.
- [ ] Add optional build integration and introduce CI enforcement once
      coverage and diagnostic quality are understood.
