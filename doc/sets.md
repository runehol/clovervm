# Sets And Frozensets

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Not started |
| Scope | Set and frozenset representation, probing, Python dispatch, construction, iteration, and algebra |
| Owning layers | Runtime set types and table, managed builtin methods, and trusted bytecode handlers |
| Validated against | CloverVM `a9c7e3f9` for the dict precedent and CPython 3.14.10 for behavior probes |
| Supersedes | N/A |

Both builtin set types use one general-key table design for arbitrary
hashable elements. Managed code runs Python hashing and equality. C++
owns bucket storage, probing primitives, and mutation. This follows the
general-key path in [Dictionaries](dictionaries.md).

## Representation And Native Types

`Set` and `FrozenSet` both derive from `SetBase`, a C++-only subclass of
`Object` that privately embeds a `SetTable` by value. `SetBase` exposes a
`const SetTable &table() const` accessor. `Set` exposes mutable operations.
A private construction path populates a fresh `FrozenSet` before
publication, and `FrozenSet` owns a cached content hash.

The concrete types have distinct, adjacent `NativeLayoutId` values. Each ID
maps to its own builtin class and heap layout metadata. A Python subclass
inherits its base's native layout. The Python classes `set` and `frozenset`
both derive from `object`, and class creation rejects multiple inheritance
from both. `SetBase` has no layout ID or Python class.

The family predicate compares the layout against the two concrete IDs.
Adjacency lets the compiler recognize a two-value range check regardless of
the first ID's parity. Keep both equality comparisons in source and verify
adjacency at compile time.

## Table Storage And Occupancy

`SetTable` stores a power-of-two array of open-addressed buckets and a
probe-structure generation. Each live bucket holds an element and its
canonical SMI hash. A never-used bucket ends a search. A tombstone
preserves the probe chain after deletion and can be reused for insertion.

`live` counts elements and supplies Python's length. `occupied` counts
live buckets plus tombstones. The counts change with the bucket state.

| Bucket change | Live count | Occupied count |
|---|---|---|
| Never used to live | Increases by one | Increases by one |
| Tombstone to live | Increases by one | Stays the same |
| Live to tombstone | Decreases by one | Stays the same |
| Rebuild | Stays the same | Resets to the live count |

Every allocated table retains at least one never-used bucket, and the
probe sequence can reach one from any starting bucket. Use the occupied
count to trigger a rebuild even when the live count is low. Rebuild before
an insertion would consume the last never-used bucket. Compact at the same
capacity if dropping tombstones leaves enough room, and grow when more
capacity is needed.

Use a managed value array for bucket storage so the heap scanner can see the
element references. A deleted bucket drops its element through the managed
write path, and rebuilding preserves the live references using the same
array ownership conventions. Moving GC will require updateable root
locations and barrier coverage for these paths.

## Managed Probing And Trusted Opcodes

Generate the core lookup and mutation methods with `CodeObjectBuilder`.
Generated code uses ordinary special-method, equality, and truth-conversion
instructions. Trusted opcodes perform callback-free operations on
`SetTable`. [Dict probe implementation](dictionaries.md#trusted-dict-opcodes)

For generated operations such as membership and equality, emit one method
for `set` and one for `frozenset` from the same C++ emitter. Each Python
class gets its own method object. The generated method checks its receiver
against the owning builtin class, accepts its subclasses, and raises
`TypeError` for an invalid receiver. For example, calling
`set.__contains__` directly with a `frozenset` receiver raises
`TypeError`. Equality accepts either family on the right and returns
`NotImplemented` for an unsupported right operand.

Each method includes the shared probe sequence directly after validation.
Trusted read opcodes assert the family invariant in debug builds and cast
the underlying `Object` directly to `const SetBase &`. Release builds reach
the table through that cast and the common accessor without selecting a
concrete layout on each step. Mutation opcodes use checked `Set` receivers.

| Operation | Proposed opcode names |
|---|---|
| Start and advance a probe | `SetProbeStart`, `SetProbeAdvance` |
| Inspect a bucket and fetch a candidate | `SetProbeForLookup`, `SetEntryKey` |
| Validate an entry after a Python call | `SetEntryStillMatches` |
| Traverse live buckets with stored hashes | `SetNextEntry` |
| Distinguish tombstones during insertion | `SetProbeForInsert` |
| Grow or commit a mutation | `SetResizeForInsert`, `SetInsertNew`, `SetDeleteEntry` |

## Lookup And Reentrancy

Lookup computes and canonicalizes the query hash once. Starting from its
initial bucket, the probe skips tombstones and entries with a different
stored hash. For a matching hash, identity is checked first. Otherwise the
stored key is the left operand of ordinary equality, followed by truth
conversion. A matching candidate is a hit and a never-used bucket is a miss.

Hashing, equality, and truth conversion can raise or mutate the table.
Start probing after hashing. Keep the receiver, query, and current
candidate in managed registers across callbacks and store positions as
indices. After equality and truth conversion, propagate any exception,
reacquire the table through the receiver, and revalidate the
probe-structure generation and candidate slot. If either changed, restart
using the original hash.

## Insertion, Growth, And Deletion

Insertion uses the same identity and equality rules as lookup. Remember the
last tombstone encountered, replacing the saved index each time the probe
passes another tombstone. An equal-key hit leaves the original element in
place and returns without growing.

An equality callback can fill the saved tombstone with an equal key while
leaving the current candidate and table generation unchanged. On reaching a
never-used bucket, check the saved slot if one was recorded. If it now holds
a live key, restart from the initial bucket with the original hash before
accepting the miss.
[CPython set insertion](https://raw.githubusercontent.com/python/cpython/3.14/Objects/setobject.c#L177)

After a validated miss, reuse the saved tombstone or the empty bucket. If
the table needs a rebuild, place existing entries using their stored
hashes, then locate an empty bucket for the new key using its computed
hash. Neither placement step invokes Python callbacks.

Deletion probes once and drops the matched element. `remove` raises
`KeyError` with the original query on a miss, while `discard` succeeds.
Membership, remove, and discard use CPython's mutable-set query rule. An
unhashable mutable set can match an equivalent stored frozenset. A miss
follows the usual outcome for each operation.

## Construction And Iteration

The existing new-only constructor path calls
`set.__new__(cls, iterable=(), /)`. It validates the class, allocates an empty
object of that class, and populates the table before returning. A direct
call to `set.__new__(cls, iterable)` also returns a populated set. CPython
allocates an empty object in `__new__` and populates it in `__init__`.

Construction and set operations on iterable inputs use CloverVM's existing
iteration protocol. The generic path calls `__iter__` and consumes the
resulting iterator. The shared iteration layer owns any fallback for
sequences that provide only `__getitem__`.

One native iterator type serves both families. It retains the owner,
records the expected live count, and scans live buckets with a numeric
cursor. A size mismatch observed by the iterator raises a sticky
`RuntimeError`. Same-size replacement can affect what the iterator
sees. On exhaustion the iterator releases the owner and remains exhausted.
Bucket traversal creates no ordering guarantee.

## Bulk Operations And Result Types

Equality compares set contents across both families. For union and
difference, an inherited named method chooses the base builtin result family
of its receiver. The corresponding binary operation uses the family of the
logical left operand. An inherited operation on a subclass thus produces a
base `set` or `frozenset`. The result builder can allocate that base type
directly. A frozen result is published after its contents are complete.
Its hash is order-independent, computed from stored element hashes, and
cacheable without running element callbacks. Mutable sets are unhashable.

Built-in set algebra operators accept the two native set families and
return `NotImplemented` for other operands so dispatch can try reflection.
Named methods such as `union` and `difference` also accept iterable inputs
through the shared iteration protocol. Managed code can drive those inputs
one item at a time using the same insertion or deletion machinery. The
single-key difference path uses ordinary hashing. Public `discard` also
supports the mutable-set query rule, so these paths share table deletion
while owning their respective hash semantics.

Preserve the order of iterator, hash, and equality callbacks when consuming
arbitrary iterables. In CPython 3.14.10, two colliding elements in a right
operand can both contribute to a successful union or difference even when
comparing them to each other would raise. Eagerly constructing a frozenset
from that operand introduces precisely that comparison. An eager list
conversion preserves the elements but runs the entire input iteration before
the first set operation. Native set-family operands can supply stored
hashes directly. Keep the source and the current key live across target
callbacks and reacquire source storage on continuation.

## Dictionary Keys-View Subtraction

Forward `dict_keys - iterable` returns a mutable `set`, including when
used by CSV's `DictWriter`. Build the left result before touching
the right operand, using the backing dict's stored key hashes when it is an
exact builtin dict. Target collisions can still call equality while building
that result. Dict subclasses take the view-iteration path. The right-hand
difference path accepts list and tuple fieldnames through the existing
iteration protocol. The view handler can use existing subtraction dispatch.

## Verification

Compare callback traces with CPython for duplicate insertion, growth,
exceptions, and keys-view subtraction. Exercise the following cases.

- Equality fills the last of two tombstones with an equal key. The outer
  insertion finds that key on restart using the hash it already computed.
- Repeated insertion and deletion leave the live count low and the occupied
  count high. Rebuilding preserves the termination invariant.
- The shared read path accepts both native layouts and their subclasses.
  Each public method rejects a receiver from the other family on a direct
  call.
- Iterators handle mutation and exhaustion. Constructors preserve the
  requested subclass. Exact dict transfer reuses stored hashes.
- Mixed algebra produces the expected result family. Frozen hashing runs
  without element callbacks. Unhashable mutable queries follow the rule
  for the specific operation.

Measure construction, lookup hits and misses, deletion and reinsertion,
and algebra on integer, string, and mixed-key sets at several sizes.
Include collisions and record callback counts and allocation footprint.
Inspect the release handler's code generation for shared base access.
