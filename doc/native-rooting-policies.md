# Native C++ Rooting Policies

| Field | Value |
|---|---|
| Document type | Design |
| Status | Proposed |
| Implementation | Partial |
| Scope | Thread-local C++ roots for tagged values and VM heap pointers |
| Owning layers | Memory owns typed access and registration lifetimes. ThreadState owns the root inventories. GC visits writable slots. |
| Validated against | `be0726c0` (2026-12-13) for the pre-migration API |
| Supersedes | N/A |

A native root keeps the current contents of a writable cell reachable across
safepoints. Choose the **type** by what the cell can hold. Choose the
**policy** by who supplies the cell and whether registration is needed.
Three policies establish roots. A fourth, `UnregisteredBorrowed`, provides
typed access to an existing cell without establishing a root.
The common stack case owns its cell inline and requires three machine words,
no allocation and no hash lookup.

## Choosing a root

Use the public aliases at call sites. **An alias ending in `Root` registers
the cell.** `Borrowed` and `BorrowedHeap` provide access only.

| Policy | Value alias | Heap alias |
|---|---|---|
| `StackOwned` | `StackRoot<T>` | `StackHeapRoot<T>` |
| `RegisteredOwned` | `RegisteredRoot<T>` | `RegisteredHeapRoot<T>` |
| `RegisteredBorrowed` | `RegisteredBorrowedRoot<T>` | `RegisteredBorrowedHeapRoot<T>` |
| `UnregisteredBorrowed` | `Borrowed<T>` | `BorrowedHeap<T>` |

Each alias fixes the policy and defaults the type to `Value` or `HeapObject`.
Only these eight convenience aliases have default template arguments.
The policy types and their storage helpers have no template defaults.
Both typing wrappers require explicit type and policy arguments. This rule
concerns template arguments, independently of constructor overloads.
Each wrapper contains one policy object. The type layer controls
construction, assignment and access.
The three rooting policies take an explicit `ThreadState *` and register the
cell for their lifetime.

```cpp
template <typename T, typename Policy> class Root;
template <typename T, typename Policy> class HeapRoot;

template <typename T = Value>
using StackRoot = Root<T, root_detail::StackOwned>;

template <typename T = Value>
using RegisteredRoot = Root<T, root_detail::RegisteredOwned>;

template <typename T = Value>
using RegisteredBorrowedRoot =
    Root<T, root_detail::RegisteredBorrowedStorage<T>>;

template <typename T = Value>
using Borrowed =
    Root<T, root_detail::UnregisteredBorrowedStorage<T>>;

template <typename T = HeapObject>
using StackHeapRoot = HeapRoot<T, root_detail::StackOwned>;

template <typename T = HeapObject>
using RegisteredHeapRoot = HeapRoot<T, root_detail::RegisteredOwned>;

template <typename T = HeapObject>
using RegisteredBorrowedHeapRoot =
    HeapRoot<T, root_detail::RegisteredBorrowedStorage<T *>>;

template <typename T = HeapObject>
using BorrowedHeap =
    HeapRoot<T, root_detail::UnregisteredBorrowedStorage<T *>>;
```

| Policy | Cell | Registration lifetime | Thread inventory |
|---|---|---|---|
| `StackOwned` | Inline | Reverse construction order | Intrusive stack |
| `RegisteredOwned` | Inline | Arbitrary order | Counted address map |
| `RegisteredBorrowed` | Supplied by caller | Arbitrary order | Same counted address map |
| `UnregisteredBorrowed` | Supplied by owner | No registration | None |

`StackRoot<>` accepts any [Value](../src/object_model/value.h), including inline
values. `StackRoot<TValue<U>>` preserves the existing typed view of a Value.
`StackHeapRoot<>` holds a nullable `HeapObject *`. `StackHeapRoot<U>` narrows the
pointer to `U *` for a HeapObject subtype. For example,
[JitCodeObject](../src/jit/jit_code_object.h) derives directly from HeapObject.
It can be rooted without converting it to a Python Object.

```cpp
StackRoot<> result(thread, value);
StackRoot<TValue<Float>> number(thread, typed_float);
StackHeapRoot<> object(thread, heap_object);
StackHeapRoot<jit::JitCodeObject> code(thread, jit_code);

RegisteredRoot<> retained(thread, value);
RegisteredHeapRoot<jit::JitCodeObject> retained_code(thread, jit_code);

RegisteredBorrowedRoot<> alias(thread, &value);
RegisteredBorrowedHeapRoot<jit::JitCodeObject> code_alias(thread, &jit_code);

Borrowed<> view(&value);
BorrowedHeap<jit::JitCodeObject> code_view(&jit_code);
```

Owned constructors take the initial value or pointer by value. Changing the
original variable afterward has no effect on the root. Borrowed constructors
take the address of an initialized writable cell. Constrain these overloads
by policy so that passing a pointer to a heap object and passing the address
of a pointer variable have distinct meanings.

### Public wrapper interfaces

Use the same access and assignment operations for all four policies.
The following declarations show the public surface apart from construction
and lifetime restrictions. Assignment writes through to the current cell.

`Root<T, Policy>` combines [Root](../src/memory/root.h) with the
[Member](../src/object_model/member.h) interface.

```cpp
using semantic_type = typename T::semantic_type;

Root &operator=(T value);
T value() const;
T operator*() const;
operator T() const;
Value raw_value() const;
decltype(auto) extract() const
    requires requires(const T &value) { value.extract(); };
```

Reuse the [typed value comparisons](../src/object_model/typed_value.h)
through `semantic_type` and `raw_value()`. Plain `Value` has no `extract()`.

`HeapRoot<T, Policy>` follows [MemberHeapPtr and HeapPtr](../src/object_model/heap_ptr.h).

```cpp
HeapRoot &operator=(T *ptr);
HeapRoot &operator=(std::nullptr_t);
HeapRoot &operator=(HeapPtr<T> ptr);

T *get() const;
T *extract() const;
T *operator->() const;
explicit operator bool() const;
operator HeapPtr<T>() const;
bool operator==(std::nullptr_t) const;
bool operator!=(std::nullptr_t) const;
```

Owned constructors take the thread first. Mirror Member's default
initialization only for default-constructible `T` other than `Value`.
Owned heap roots can start null or accept `nullptr`, `T *` or `HeapPtr<T>`.
Borrowing always requires a real slot address, even for a null referent.
An empty private base, `root_detail::RootAllocation<Policy>`, deletes direct
`new` and `new[]` only for stack roots. The storage policy remains a member.
Conversions and extraction yield snapshots with no registration of their own.

### Borrowed cell types and lifetimes

A borrowed heap root takes `T **`
and accesses the original cell as `T **`. Never convert a derived double
pointer to `HeapObject **`. Similarly, a borrowed typed value must preserve
the external cell's type. A freely assignable `Value` cell cannot promise
that subsequent writes through another alias satisfy `TValue<U>`.

Both borrowed forms require the owner’s cell to outlive every borrow and
remain at a fixed address throughout. The owner can be a stack frame or
another source of stable storage. This lifetime requirement applies even
when the view never registers the cell.

For example, `code_view.get()` returns the current `jit::JitCodeObject *`.
The returned pointer is a snapshot. Reassigning the cell or relocating the
object does not update a previously extracted pointer. Read the cell again
after re-entry before using the object.

### Pure borrowing

`Borrowed` and `BorrowedHeap` store only the slot address. Copy construction
creates another view of that cell without registering it. Same-type copy
assignment is deleted to prevent accidental rebinding. Assign a value or
pointer to update the original cell.

```cpp
Borrowed<> view(&value);
auto copy = view;            // Both views address the same cell.
copy = Value::None();        // Updates value.
// copy = view;              // Rejected.
```

In the example above, `code_alias` registers the variable `jit_code`.
`code_view` observes a collector rewrite of that same variable. Destroying
`code_alias` removes its registration even if `code_view` still exists.
The view alone cannot keep the object alive or make GC update the cell.

Across a safepoint an independent root or scanner must cover the exact
cell the view borrows. Rooting another copy of the
pointer can keep the object alive while leaving the viewed pointer stale.

### Borrowing a C API handle

Inside the [extension layer](../src/api/extension_handle.h), a valid
`clover_handle` encodes the address of a live `Value` cell. Recover the
original pointer type and borrow that slot directly.

```cpp
Borrowed<Value> input(reinterpret_cast<Value *>(handle));
```

Keep handle decoding inside the extension layer and preserve existing
sentinel checks. The slot is a plain `Value`. No enclosing `Cell` is
required. Taking `&handle` would address the opaque token itself, while
`resolve_handle(handle)` would give a snapshot of the contents.

The [native call](indirect-native-handles.md) supplies the frame slot or
stable overflow cell and keeps it visible to GC. Read `input.value()` again
after re-entry. End the borrow within the originating call. This requires
no additional registration or change to the public C API.

## Storage and registration

The following sketches show stored fields only. Each wrapper has a single
`Policy policy_` member. Keep the three registering forms at fixed addresses
and disable copying and moving for them. Assignment replaces the referent in place.

```cpp
union Cell {
    Value value_;
    HeapObject *heap_;
};

struct StackOwned {
    Cell cell_;
    ThreadState *thread_;
    StackOwned *previous_;
};

struct RegisteredOwned {
    Cell cell_;
    ThreadState *thread_;
};

template <typename Slot>
struct RegisteredBorrowedStorage {
    Slot *address_;
    ThreadState *thread_;
};

template <typename Slot>
struct UnregisteredBorrowedStorage {
    Slot *address_;
};
```

The two borrowed policies select typed storage internally. For a heap
pointer, Slot is itself a pointer. Only `RegisteredBorrowed` also uses the
stored address for registration. There is no second copy
of the referent or separate pointer to a registration node.

Both owners place the cell first. Initialize the appropriate union member
before publishing the root and unregister before destroying the cell. The
wrapper always accesses the same active member. A value can change from an
inline integer to a managed pointer while remaining a Value throughout.
The typed layer adds no runtime discriminator.

### Internal policy interface

Both owning policies expose these operations to the wrapper. The intrusive
`StackOwned` node is a single non-templated type for all roots on the stack.

```cpp
Value &value_slot() { return cell_.value_; }
const Value &value_slot() const { return cell_.value_; }
HeapObject *&heap_slot() { return cell_.heap_; }
HeapObject *heap_slot() const { return cell_.heap_; }
```

Construction selects the active member from the initial `Value` or
`HeapObject *`. Only the matching wrapper calls its accessor. A value wrapper
encodes and decodes its typed value using `raw_value()` and
`T::from_value_unchecked()`. A heap wrapper stores a base pointer and recovers
the declared subtype on read. Keep these writable references private to the
implementation so callers cannot bypass the wrapper's assignment type.

Borrowed storage exposes only the matching accessor, preserving the actual
cell type. For example, mutable `heap_slot()` returns `T *&` for a `T **`
address, and mutable `value_slot()` returns `T &` for a `T *` value cell.
The wrapper can read and assign that typed value directly. Only registration
and GC visitation erase the slot address.

### Stack

Both [stack aliases](../src/memory/root.h) contain a
[stack node](../src/memory/root_policy.h) with an inline cell.
Push by saving the thread's head and installing the node. Pop by asserting
that the node is the head and restoring its predecessor.
StackRoot and StackHeapRoot share one LIFO order per thread.

### Arbitrary removal

The last data member of ThreadState is an inline hash map from writable
cell address to registration count. The JIT transition context remains at
offset zero and the standard-layout assertion remains in force.
The owned form derives the key from `&cell_`. The borrowed form uses
the supplied address. Neither stores an iterator into the map.

1. Register by inserting a count of one or incrementing the existing count.
2. Visit each distinct address once per map traversal.
3. Unregister by decrementing a positive count and erasing the entry at zero.
   An unmatched removal is a programming error. Counts must never wrap.

Two registrations of the same variable share a count. If that variable is
reassigned or repaired by GC, both registrations follow its new contents.
Two variables pointing to one object require two entries because both cells
must be rewritten. Counts govern registration lifetime only.

Map insertion can allocate native memory. Neither map growth nor erasure
moves the registered cells. All registrations must end before thread teardown.
A borrowed cell must stay live, writable and at a fixed address through the
last unregister. This also applies to any additional registration borrowing
an owned cell. Arbitrary removal does not extend the lifetime of its storage.

## What the collector sees

Keep [ThreadState's native visitor](../src/runtime/thread_state.h) as the
single entry point for [VM root enumeration](../src/runtime/virtual_machine.cpp).
The [visitor](../src/memory/native_root_slots.h) constructs a temporary slot
for each stack node in newest-first order, then one per registered address.

```cpp
for (auto *node = stack_roots_; node; node = node->previous_)
    visitor(HeapReferenceSlot(&node->cell_));
for (const auto &[address, count] : registered_roots_)
    visitor(HeapReferenceSlot(address));
```

The walk is synchronous. No inventory mutation, managed allocation, re-entry
or nested safepoint is allowed during enumeration. The thread inventories
must be quiescent. Registry order has no semantic significance.

[HeapReferenceSlot](../src/memory/heap_reference_slot.h) takes a writable
address. It copies the word into a temporary integer and checks the
[pointer bits](../src/object_model/value_tags.h). Inline values and null
pointers yield no edge. Both kinds of pointer cell already contain the VM's
tagged heap address. [TracingCollector](../src/gc/tracing_collector.h) can
therefore mark or forward the object and rewrite the original slot using
the existing byte-copy operation. The collector never reads an inactive
union member. This depends on CloverVM's shared pointer representation and
one-word cells. It does not permit arbitrary C++ union type punning.

## Implementation plan

Work in dependency order. Check off a step only after its checks pass.
Steps 3a, 3b and 4 each build independently. Keep the mechanical rename
separate from the storage change so the latter can be reviewed in isolation.

### 1. Establish the storage and access contracts

- [x] Define the one-word union and the two non-templated owning layouts.
  Define typed borrowed storage for value cells and pointer variables.
  Keep the intrusive node independent of the wrapper type. Test the two
  active-member paths separately, including an inline value changing to a
  pointer and a null heap pointer becoming non-null.
- [x] Check size and member order at compile time on 64-bit targets. Expect
  one word for the cell and pure view, two for each registered form and
  three for the stack node. Verify that a derived pointer variable stays
  typed through write-through access. Reject incompatible slot addresses.

### 2. Connect registration to the thread

- [x] Add the intrusive stack head and counted address map to
  [ThreadState](../src/runtime/thread_state.h). Implement registration in
  policy constructors and removal in destructors.
  Check both inventories at thread teardown and in
  [pop_thread_for_testing](../src/runtime/virtual_machine.cpp).
- [x] Exercise [native root enumeration](../tests/test_root.cpp)
  with mixed stack types, LIFO violations, out-of-order map removal,
  duplicate registrations, two addresses holding the same object, map
  growth and separate threads. Verify one visit per map key, a surviving
  registration after the first removal and no visit after the last.
  Confirm stack push and pop perform no allocation and pure views never
  change either inventory.

Verification for steps 1 and 2 (2026-12-13) passed all 50 focused root
and thread tests and all 2,622 tests run by `ninja -C build-debug all check`.
An optimized AArch64 probe of mixed stack registration showed only loads
and stores for push and pop, with no allocation or map calls.

### 3a. Rename owned roots mechanically

- [x] Add a temporary `StackRoot<T = Value>` alias for the existing `Root<T>`.
  Replace every one-argument use in sources and tests, including the four
  [interpreter](../src/runtime/interpreter.cpp) declarations. Preserve all
  template arguments, construction order and reload sites. Verify that
  reversing the rename and formatting restores the original callers, then
  run `ninja -C build-debug all check`.

Step 3a landed in `5247c30d`. Reversing the 652 replacements and formatting
restored all 61 caller files exactly. All 2,622 regular Debug tests passed.

### 3b. Implement the typed wrappers

Keep the implementation in [root.h](../src/memory/root.h). Each wrapper
stores one policy by value. Constrain its constructors to the chosen policy.
Owned value roots store `value.raw_value()` and reconstruct `T` on read.
Borrowed roots access a real `T` or `T *` cell directly. Keep the public
aliases above as the call-site boundary. No new thread or collector state
is needed.

Preserve copy-list initialization of stack root arrays in
[interpreter tests](../tests/test_interpreter.cpp) and the optional typed
roots in [expanded calls](../src/runtime/expanded_call.cpp). Check that
copy construction preserves the borrowed address, same-type assignment is
rejected and assigning a value through either view updates the same cell.

- [x] Implement the two typing wrappers and all eight aliases. Replace the
  temporary alias with `StackRoot<T> = Root<T, root_detail::StackOwned>`.
  Verify all eight alias defaults and explicit specializations, the absence
  of defaults below the alias layer, constructor constraints, conversions,
  assignment, extraction and the copy/move restrictions on registrations.
- [x] Extend the [repeated movement test](../tests/test_gc_mark_phase.cpp)
  with owned value and heap roots plus borrowed variables. Force two moves
  of test objects. Check rewritten aliases, including a pure view over an
  independently registered variable. Verify an unregistered view alone
  contributes no root. Exercise a real
  [JIT code object](../tests/test_jit_code_object.cpp) through HeapRoot
  without admitting its layout for movement.

Step 3b verification passed 73 focused tests and all 2,626 regular Debug
tests. An optimized AArch64 probe checked the default type and size of each
alias and confirmed that stack registration remained allocation-free.

### 4. Replace external slot registrations and retire ScopedRoot

Obtain separate approval for interpreter changes beyond the step 3a
renames. Follow the [runtime instructions](../src/runtime/AGENTS.md).

- [x] **4a.** Migrate [slow call resolution](../src/runtime/call_target.cpp)
  and [descriptor mutation](../src/runtime/protocol_helper_functions.cpp)
  to owned stack roots. Update the callable in its root on each retry and
  reload the receiver and right-hand side after binding the hook. Both
  forced-reclamation fixtures and all 2,626 regular Debug tests passed.
  Compare [callable descriptor, setter and deleter benchmarks](../benchmark/descriptor_attributes.py)
  before and after the migration.
- [x] **4b.** In [run_generic_operator_step](../src/runtime/operator_walk.cpp),
  replace the temporary operand array with three named `StackRoot<>` locals
  in original operand order. Pass each by `const StackRoot<> &` to
  [invoke_operator_candidate_slow](../src/runtime/interpreter.h). Select
  the receiver by operand order and read the arguments from the roots after
  descriptor binding. Copy all three repaired values back before handling
  the call outcome, including binding failure and `NotImplemented` retries.
  Keep this work inside the generic step so trusted handlers and direct
  function dispatch incur no additional rooting. Verify
  `inplace_operator_retry_reloads_operands_after_reentry` and cover reflected
  arguments and the third operand across binding. Root the bound hook in
  `bind_and_call_special_method` for both callers. All 2,627 regular Debug
  tests and three forced-reclamation operator fixtures passed. Compare the
  [four operator descriptor benchmarks](../benchmark/descriptor_attributes.py)
  with direct item access and list assignment as controls.
- [x] **4c.** Share allocation-free code and accumulator rooting in
  [interpreter re-entry](../src/runtime/interpreter.cpp). Restore both
  values and rebuild the PC from the rooted code and saved offset. Root
  the iterator and needle on the stack. [Rewrite tests](../tests/test_interpreter.cpp)
  passed for binding failure, call failure and normal return. All 2,627
  regular Debug tests and the Release opcode frame check passed. The
  [membership benchmark](../benchmark/descriptor_attributes.py) changed
  by less than 0.3% in each order. Descriptor-backed binary throughput
  fell 1.6% across pooled medians.
- [x] **4d.** Classify each remaining external registration by the cell
  read after re-entry.
  Prefer an owned stack root for locals and reload through it. Use registered
  borrowing where the original cell must be repaired and native map
  allocation is acceptable. Use a pure view only when an independent
  scanner already covers that exact cell.
- [x] Convert remaining fixtures, remove the old chain, header and friend
  access, and update [ownership guidance](typed-handles-and-expected.md#ownership)
  and active repository instructions. Search for stale uses and includes.
  Confirm the final visitor walks only the stack and the map.

Step 4d passed 157 focused tests after fixture migration and all 2,623
regular Debug tests after removing the legacy chain. On ARM64 the stack
head reused the old chain's offset. The registration map moved eight
bytes earlier. All other field offsets and the size of ThreadState stayed
unchanged.

### 5. Verify native handle compatibility and complete validation

- [ ] In [native module tests](../tests/test_native_module_build.cpp),
  borrow argument, fixed-frame and overflow handle cells. Demonstrate
  visibility of a rewrite through the original slot across re-entry with
  no extra registration. Keep the borrow within the native call. This
  check requires no migration of production extension API callers.
- [ ] Format touched C++ files, run focused root, thread, interpreter and
  native module tests, then run `ninja -C build-debug all check` under the
  shared build lock. Run relevant forced-reclamation fixtures separately in Release
  because [the check target](../tests/CMakeLists.txt) excludes heavy suites.
  The separate 4c run was parked. The three operator fixtures and membership
  iterator fallback remain outstanding for final validation.
  Record results and any outstanding cases before marking the work complete.

The plan leaves frame layout, persistent VM roots, the public C API,
bytecode, codegen, JIT policy, write barriers, collection scheduling and
production layout mobility unchanged.
