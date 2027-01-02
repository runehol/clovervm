#include "builtin_types/bytearray.h"
#include "builtin_types/bytes.h"
#include "memory/heap_constants.h"
#include "memory/native_layout_descriptor.h"
#include "memory/native_root_slots.h"
#include "memory/root.h"
#include "memory/slab_pool.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "platform/file_io.h"
#include "runtime/trusted_handler.h"
#include "test_helpers.h"
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

using namespace cl;

TEST(ByteArray, LayoutTracesOwnerBackingAndIterator)
{
    const auto &references =
        native_layout_descriptor_for(NativeLayoutId::ByteArray).references;
    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(Object::native_static_reference_count() +
                  RawArray<uint8_t>::embedded_value_count,
              references.static_reference_count);
    EXPECT_EQ(sizeof(ByteArray),
              native_layout_descriptor_for(NativeLayoutId::ByteArray)
                  .object_size.static_size_in_bytes);
    EXPECT_EQ(Object::native_static_reference_count() + 2,
              native_layout_descriptor_for(NativeLayoutId::ByteArrayIterator)
                  .references.static_reference_count);
    EXPECT_EQ(ReferenceKind::StaticSpan,
              native_layout_descriptor_for(NativeLayoutId::RawArrayBacking)
                  .references.kind);
}

TEST(HeavyByteArray, SemanticsAndCallbacksSurviveEverySafepointReclamation)
{
    for(const char *path: {"tests/python/builtin_bytearray.py",
                           "tests/python/builtin_bytearray_callbacks.py",
                           "tests/python/builtin_bytearray_comparisons.py",
                           "tests/python/builtin_bytearray_errors.py",
                           "tests/python/builtin_bytearray_copies.py",
                           "tests/python/builtin_bytearray_slices.py",
                           "tests/python/builtin_bytearray_limits.py",
                           "tests/python/builtin_bytearray_methods.py",
                           "tests/python/builtin_bytearray_methods_limits.py",
                           "tests/python/builtin_bytearray_search_limits.py",
                           "tests/python/builtin_bytearray_split_limits.py",
                           "tests/python/forced_reclamation/"
                           "bytearray_search_and_split.py"})
    {
        SCOPED_TRACE(path);
        std::ifstream input(path);
        ASSERT_TRUE(input);
        std::string source((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
        std::wstring wide(source.begin(), source.end());
        test::VmTestContext context;
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        EXPECT_FALSE(context.run_file(wide.c_str()).is_exception_marker());
    }
}

TEST(HeavyBinaryStrip, SemanticsSurviveEverySafepointReclamation)
{
    std::ifstream input("tests/python/binary_strip.py");
    ASSERT_TRUE(input);
    std::string source((std::istreambuf_iterator<char>(input)),
                       std::istreambuf_iterator<char>());
    std::wstring wide(source.begin(), source.end());
    test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context.run_file(wide.c_str()).is_exception_marker());
}

TEST(ByteArray, SynchronousWritableBorrowPreservesLengthAndUnwrittenSuffix)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Value result = context.run_file(L"bytearray(5)\n");
    ASSERT_FALSE(result.is_exception_marker());
    StackRoot<TValue<ByteArray>> owner(
        context.thread(), TValue<ByteArray>::from_value_assumed(result));
    int descriptors[2];
    ASSERT_EQ(0, pipe(descriptors));
    ASSERT_EQ(2, write(descriptors[1], "AB", 2));
    FileResult read{};
    // Pending collection is deliberately left pending throughout the native
    // borrow; neither the borrow nor platform read enters a safepoint.
    context.vm().request_collection(cl::CollectionKind::Full);
    with_bytearray_writable_bytes(context.thread(), owner.value(),
                                  [&](std::span<uint8_t> bytes) noexcept {
                                      read = platform_file_read(descriptors[0],
                                                                bytes.data(),
                                                                bytes.size());
                                  });
    EXPECT_EQ(0, read.error);
    EXPECT_EQ(2, read.value);
    EXPECT_EQ(5, owner.extract()->size());
    const uint8_t expected[] = {'A', 'B', 0, 0, 0};
    EXPECT_TRUE(std::equal(owner.extract()->view().begin(),
                           owner.extract()->view().end(), std::begin(expected),
                           std::end(expected)));
    ASSERT_TRUE(context.thread()->safepoint_requested());
    ASSERT_FALSE(context.run_file(L"pass\n").is_exception_marker());
    EXPECT_FALSE(context.thread()->safepoint_requested());
    EXPECT_EQ('A', owner.extract()->view()[0]);
    EXPECT_EQ(0, close(descriptors[0]));
    EXPECT_EQ(0, close(descriptors[1]));
    owner.extract()->items.clear();
    bool entered = false;
    with_bytearray_writable_bytes(
        context.thread(), owner.value(),
        [&](std::span<uint8_t> bytes) noexcept { entered = bytes.empty(); });
    EXPECT_TRUE(entered);
}

TEST(ByteArray, ExhaustionReleasesSourceAndItsBackingWhileIteratorStaysAlive)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto next_name =
        context.vm().get_or_create_interned_string_value(L"__next__");
    const void *backing_address;
    StackRoot<Value> iterator(thread, Value::None());
    {
        StackRoot<TValue<ByteArray>> source(
            thread, thread->make_object_value<ByteArray>());
        // Give a one-item source a dedicated large backing so its release can
        // be observed independently of unrelated objects in ordinary allocation
        // slabs.
        source.extract()->items.resize(thread, source.extract(),
                                       2 * LargeAllocationSize);
        source.extract()->items.resize(thread, source.extract(), 1);
        source.extract()->items[0] = 7;
        backing_address = source.extract()->view().data();
        iterator = thread->make_object_value<ByteArrayIterator>(source.value())
                       .raw_value();
        context.vm().request_collection(cl::CollectionKind::Full);
        EXPECT_EQ(Value::from_smi(7), thread->call_clovervm_method(
                                          iterator.raw_value(), next_name));
        // Returning the last item is not yet exhaustion.
        ASSERT_TRUE(
            thread->call_clovervm_method(iterator.raw_value(), next_name)
                .is_exception_marker());
        ASSERT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        EXPECT_EQ(
            thread->class_for_native_layout(NativeLayoutId::StopIteration),
            thread->class_of_value(
                thread->pending_exception_object().raw_value()));
        thread->clear_pending_exception();
        source.extract()->items.push_back(thread, source.extract(), 9);
        ASSERT_TRUE(
            thread->call_clovervm_method(iterator.raw_value(), next_name)
                .is_exception_marker());
        thread->clear_pending_exception();
    }
    ASSERT_EQ(0u, thread->managed_entry_depth());
    context.vm().request_collection(cl::CollectionKind::Full);
    ASSERT_TRUE(thread->call_clovervm_method(iterator.raw_value(), next_name)
                    .is_exception_marker());
    thread->clear_pending_exception();
    EXPECT_FALSE(
        context.vm().get_slab_pool().contains_active_address_for_testing(
            backing_address));
}

TEST(ByteArray, StoredPayloadExtensionReusesCapacityWithoutHeapAllocation)
{
    // bytes, another bytearray, self, and both empty payload forms.
    for(int kind = 0; kind < 5; ++kind)
    {
        SCOPED_TRACE(kind);
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        StackRoot<TValue<ByteArray>> target(
            thread, thread->make_object_value<ByteArray>());
        target.extract()->items.reserve(thread, target.extract(), 64);
        target.extract()->items.resize(thread, target.extract(), 2);
        target.extract()->items[0] = 'A';
        target.extract()->items[1] = 'B';
        StackRoot<Value> source(thread, target.raw_value());
        const uint8_t payload[] = {'C', 'D'};
        if(kind == 0 || kind == 3)
            source = thread
                         ->make_object_value<Bytes>(
                             kind == 0 ? std::span<const uint8_t>(payload)
                                       : std::span<const uint8_t>{})
                         .raw_value();
        else if(kind == 1 || kind == 4)
        {
            auto other = thread->make_object_value<ByteArray>();
            source = other.raw_value();
            if(kind == 1)
            {
                other.extract()->items.resize(thread, other.extract(), 2);
                other.extract()->items[0] = 'C';
                other.extract()->items[1] = 'D';
            }
        }
        auto extend_name =
            context.vm().get_or_create_interned_string_value(L"extend");
        // Warm the method and entry adapter before measuring the steady path.
        ASSERT_EQ(Value::None(),
                  thread->call_clovervm_method(target.raw_value(), extend_name,
                                               source.value()));
        target.extract()->items.resize(thread, target.extract(), 2);
        context.vm().clear_safepoint_request();
        const void *backing = target.extract()->view().data();
        auto &heap = context.vm().get_slab_pool();
        size_t slots_before = heap.stable_allocated_slots_for_testing();
        size_t immortal_bytes_before =
            context.vm().immortal_bytes_reserved_for_testing();
        size_t safepoints = 0;
        context.vm().set_safepoint_callback_for_testing(
            [](void *state, ThreadState *, Value, Value *, CodeObject *,
               uint32_t, const PublishedFrameState &) {
                ++*static_cast<size_t *>(state);
            },
            &safepoints);
        Value result = thread->call_clovervm_method(
            target.raw_value(), extend_name, source.value());
        context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
        ASSERT_EQ(Value::None(), result);
        EXPECT_EQ(0u, safepoints);
        EXPECT_EQ(slots_before, heap.stable_allocated_slots_for_testing());
        EXPECT_EQ(immortal_bytes_before,
                  context.vm().immortal_bytes_reserved_for_testing());
        EXPECT_EQ(backing, target.extract()->view().data());
        EXPECT_EQ(64u, target.extract()->items.capacity());
        EXPECT_EQ(kind >= 3 ? 2u : 4u, target.extract()->size());
        EXPECT_EQ('A', target.extract()->items[0]);
        EXPECT_EQ('B', target.extract()->items[1]);
        if(kind < 3)
        {
            EXPECT_EQ(kind == 2 ? 'A' : 'C', target.extract()->items[2]);
            EXPECT_EQ(kind == 2 ? 'B' : 'D', target.extract()->items[3]);
        }
    }
}

TEST(ByteArray, SliceAssignmentRootsIndexAcrossIterableCollection)
{
    test::VmTestContext context;
    bool saw_slice = false;
    context.vm().set_allocation_budget_for_testing(DefaultSlabSize);
    context.vm().set_safepoint_callback_for_testing(
        [](void *opaque, ThreadState *thread, Value, Value *, CodeObject *,
           uint32_t, const PublishedFrameState &) {
            if(!thread->get_machine()->safepoint_requests().requested(
                   SafepointAction::AllocationPressure))
                return;
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                HeapObject *object = slot.load_pointer();
                if(object &&
                   object->native_layout_id() == NativeLayoutId::Slice)
                    *static_cast<bool *>(opaque) = true;
            });
        },
        &saw_slice);
    Value result = context.run_file(LR"(
target = bytearray(b'abc')
class Items:
    def __iter__(self):
        target.append(100)
        scratch = bytearray(128 * 1024)
        return iter([88])
target[-2:] = Items()
target == bytearray(b'abX')
)");
    context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
    EXPECT_EQ(Value::True(), result);
    EXPECT_TRUE(saw_slice);
}

TEST(ByteArray, SliceSetterCacheCopiesStoredPayloadWithoutAllocating)
{
    for(bool from_bytes: {false, true})
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        Value function_value =
            context.run_file(L"def assign(target, key, value):\n"
                             L"    target[key] = value\n"
                             L"assign\n");
        ASSERT_TRUE(has_native_layout<Function>(function_value));
        StackRoot<TValue<Function>> function(
            thread, TValue<Function>::from_value_assumed(function_value));
        StackRoot<Value> key(thread, context.run_file(L"slice(1, 1)\n"));
        ASSERT_FALSE(key.value().is_exception_marker());
        StackRoot<TValue<ByteArray>> target(
            thread, thread->make_object_value<ByteArray>());
        target.extract()->items.reserve(thread, target.extract(), 64);
        target.extract()->items.resize(thread, target.extract(), 2);
        target.extract()->items[0] = 'A';
        target.extract()->items[1] = 'B';
        StackRoot<Value> source(
            thread,
            context.run_file(from_bytes ? L"b'CD'\n" : L"bytearray(b'CD')\n"));
        ASSERT_FALSE(source.value().is_exception_marker());
        ASSERT_EQ(Value::None(), thread->call_clovervm_function(
                                     function.value(), target.raw_value(),
                                     key.value(), source.value()));
        auto *code = function.extract()->code_object.extract();
        ASSERT_EQ(1u, code->inline_caches.operator_caches.size());
        const auto &cache = code->inline_caches.operator_caches[0];
        ASSERT_FALSE(cache.trusted_handler.is_null());
        auto metadata = context.vm().trusted_handler_metadata(
            cache.trusted_handler.target(TrustedHandlerArity::Ternary));
        ASSERT_TRUE(metadata.has_value());
        EXPECT_EQ(TrustedHandlerEffects::MayRaise |
                      TrustedHandlerEffects::MutateExistingObjects |
                      TrustedHandlerEffects::Allocate |
                      TrustedHandlerEffects::MayEnterSafepoint |
                      TrustedHandlerEffects::CallPython,
                  metadata->effects);
        target.extract()->items.resize(thread, target.extract(), 2);
        target.extract()->items[1] = 'B';
        context.vm().clear_safepoint_request();
        const void *backing = target.extract()->items.data();
        auto &heap = context.vm().get_slab_pool();
        auto slots_before = heap.stable_allocated_slots_for_testing();
        size_t immortal_bytes_before =
            context.vm().immortal_bytes_reserved_for_testing();
        ASSERT_EQ(Value::None(), thread->call_clovervm_function(
                                     function.value(), target.raw_value(),
                                     key.value(), source.value()));
        EXPECT_EQ(slots_before, heap.stable_allocated_slots_for_testing());
        EXPECT_EQ(immortal_bytes_before,
                  context.vm().immortal_bytes_reserved_for_testing());
        EXPECT_EQ(backing, target.extract()->items.data());
        EXPECT_EQ(64u, target.extract()->items.capacity());
        const uint8_t expected[] = {'A', 'C', 'D', 'B'};
        EXPECT_TRUE(std::equal(target.extract()->view().begin(),
                               target.extract()->view().end(),
                               std::begin(expected), std::end(expected)));
    }
}

TEST(ByteArray, ItemOperatorsCacheSmiAndSliceHandlers)
{
    for(const wchar_t *body: {L"def op(a, k):\n    return a[k]\nop\n",
                              L"def op(a, k):\n    a[k] = 65\nop\n",
                              L"def op(a, k):\n    del a[k]\nop\n",
                              L"def op(a, k):\n    a[k] = b'AB'\nop\n"})
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        StackRoot<TValue<Function>> function(
            thread,
            TValue<Function>::from_value_assumed(context.run_file(body)));
        bool set = std::wstring(body).find(L"a[k] =") != std::wstring::npos;
        bool scalar_set =
            std::wstring(body).find(L"= 65") != std::wstring::npos;
        for(const wchar_t *key_source:
            {L"0\n", L"slice(None)\n", L"slice(None, None, -1)\n"})
        {
            if((scalar_set && key_source[0] != L'0') ||
               (set && !scalar_set && key_source[0] == L'0'))
                continue;
            StackRoot<Value> key(thread, context.run_file(key_source));
            for(int repeat = 0; repeat < 2; ++repeat)
            {
                StackRoot<Value> target(
                    thread, context.run_file(L"bytearray(b'CD')\n"));
                ASSERT_FALSE(thread
                                 ->call_clovervm_function(function.value(),
                                                          target.value(),
                                                          key.value())
                                 .is_exception_marker());
                const auto &caches = function.extract()
                                         ->code_object.extract()
                                         ->inline_caches.operator_caches;
                ASSERT_EQ(1u, caches.size());
                ASSERT_FALSE(caches[0].trusted_handler.is_null());
                auto metadata = context.vm().trusted_handler_metadata(
                    caches[0].trusted_handler.target(
                        set ? TrustedHandlerArity::Ternary
                            : TrustedHandlerArity::Binary));
                ASSERT_TRUE(metadata.has_value());
                EXPECT_EQ(set || std::wstring(body).find(L"del a[k]") !=
                                     std::wstring::npos,
                          has_trusted_handler_effects(
                              metadata->effects,
                              TrustedHandlerEffects::MutateExistingObjects));
                EXPECT_TRUE(
                    caches[0].matches_binary(target.value(), key.value()));
            }
        }
    }
}

TEST(ByteArray, ConstructionAndBasicMutationSurviveCollection)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    Value result = context.run_file(L"assert len(bytearray()) == 0\n"
                                    L"assert len(bytearray(3)) == 3\n"
                                    L"a = bytearray([65, 66, 67])\n"
                                    L"copy = bytearray(a)\n"
                                    L"a.clear()\n"
                                    L"assert len(a) == 0 and len(copy) == 3\n"
                                    L"a.append(68)\n"
                                    L"copy.append(69)\n"
                                    L"copy\n");
    ASSERT_TRUE(has_native_layout<ByteArray>(result));
    const uint8_t expected[] = {'A', 'B', 'C', 'E'};
    auto view = result.get_ptr<ByteArray>()->view();
    EXPECT_TRUE(std::equal(view.begin(), view.end(), std::begin(expected),
                           std::end(expected)));
}

TEST(ByteArray, IterationRepresentationAndImmutableCopiesSurviveCollection)
{
    test::VmTestContext context;
    context.vm().start_forcing_safepoints(
        cl::SafepointAction::ExplicitFullCollection);
    EXPECT_FALSE(context
                     .run_file(L"a = bytearray(b'AB')\n"
                               L"assert repr(a) == \"bytearray(b'AB')\"\n"
                               L"assert str(a) == repr(a)\n"
                               L"assert list(a) == [65, 66]\n"
                               L"b = bytes(a)\n"
                               L"assert a == b and b == a and a != b'AC'\n"
                               L"a.clear()\n"
                               L"assert b == b'AB' and a == b''\n")
                     .is_exception_marker());
}

TEST(ByteArray, AllComparisonCachesAndReflectedHandlersPreserveOrdering)
{
    const wchar_t *operators[] = {L"==", L"!=", L"<", L"<=", L">", L">="};
    const bool expected[] = {false, true, true, true, false, false};
    const wchar_t *reflected[] = {L"__eq__", L"__ne__", L"__gt__",
                                  L"__ge__", L"__lt__", L"__le__"};
    for(size_t op = 0; op < std::size(operators); ++op)
    {
        SCOPED_TRACE(op);
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        std::wstring source = L"def compare(left, right):\n    return left ";
        source += operators[op];
        source += L" right\ncompare\n";
        StackRoot<TValue<Function>> function(
            thread, TValue<Function>::from_value_assumed(
                        context.run_file(source.c_str())));
        for(int kind = 0; kind < 3; ++kind)
        {
            SCOPED_TRACE(kind);
            StackRoot<Value> left(
                thread, context.run_file(kind == 2 ? L"b'ab'\n"
                                                   : L"bytearray(b'ab')\n"));
            StackRoot<Value> right(
                thread,
                context.run_file(kind == 1 ? L"b'b'\n" : L"bytearray(b'b')\n"));
            for(int repeat = 0; repeat < 2; ++repeat)
            {
                EXPECT_EQ(expected[op] ? Value::True() : Value::False(),
                          thread->call_clovervm_function(
                              function.value(), left.value(), right.value()));
                const auto &caches = function.extract()
                                         ->code_object.extract()
                                         ->inline_caches.operator_caches;
                ASSERT_EQ(1u, caches.size());
                if(kind == 2)
                {
                    // The first bytes method remains the cached entry; its
                    // NotImplemented continuation resolves the reflected
                    // handler.
                    ASSERT_NE(nullptr, caches[0].function);
                    Value method =
                        context.vm().bytearray_class()->get_own_property(
                            context.vm().get_or_create_interned_string_value(
                                reflected[op]));
                    auto resolver = method.get_ptr<Function>()
                                        ->code_object.extract()
                                        ->trusted_handler_resolver;
                    ASSERT_NE(nullptr, resolver);
                    auto resolution = resolver(
                        &context.vm(), ShapeKey::from_value(left.value()),
                        ShapeKey::from_value(right.value()),
                        TrustedHandlerOperandOrder::Reflected,
                        TrustedHandlerArity::Binary);
                    ASSERT_TRUE(resolution.has_trusted_handler());
                    EXPECT_EQ(expected[op] ? Value::True() : Value::False(),
                              resolution.binary()(thread, left.value(),
                                                  right.value()));
                    auto metadata = context.vm().trusted_handler_metadata(
                        erase_trusted_handler_target(resolution.binary()));
                    ASSERT_TRUE(metadata.has_value());
                    EXPECT_EQ(TrustedHandlerEffects::None, metadata->effects);
                    continue;
                }
                ASSERT_FALSE(caches[0].trusted_handler.is_null());
                EXPECT_TRUE(
                    caches[0].matches_binary(left.value(), right.value()));
                auto metadata = context.vm().trusted_handler_metadata(
                    caches[0].trusted_handler.target(
                        TrustedHandlerArity::Binary));
                ASSERT_TRUE(metadata.has_value());
                EXPECT_EQ(TrustedHandlerEffects::None, metadata->effects);
            }
        }
    }
}

TEST(ByteArray, ConvenienceMutationsReuseBackingWithoutHeapAllocation)
{
    for(int operation = 0; operation < 4; ++operation)
    {
        SCOPED_TRACE(operation);
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        StackRoot<TValue<ByteArray>> target(
            thread, thread->make_object_value<ByteArray>());
        target.extract()->items.reserve(thread, target.extract(), 64);
        auto name = context.vm().get_or_create_interned_string_value(
            operation == 0   ? L"pop"
            : operation == 1 ? L"insert"
            : operation == 2 ? L"remove"
                             : L"reverse");
        auto reset = [&]() {
            target.extract()->items.resize(thread, target.extract(), 3);
            target.extract()->items[0] = 'A';
            target.extract()->items[1] = 'B';
            target.extract()->items[2] = 'C';
        };
        auto mutate = [&]() -> Value {
            if(operation == 0)
                return thread->call_clovervm_method(target.raw_value(), name);
            if(operation == 1)
                return thread->call_clovervm_method(target.raw_value(), name,
                                                    Value::from_smi(1),
                                                    Value::from_smi('X'));
            if(operation == 2)
                return thread->call_clovervm_method(target.raw_value(), name,
                                                    Value::from_smi('B'));
            return thread->call_clovervm_method(target.raw_value(), name);
        };
        reset();
        ASSERT_FALSE(mutate().is_exception_marker());
        reset();
        context.vm().clear_safepoint_request();
        auto &heap = context.vm().get_slab_pool();
        size_t slots_before = heap.stable_allocated_slots_for_testing();
        size_t immortal_bytes_before =
            context.vm().immortal_bytes_reserved_for_testing();
        const void *backing = target.extract()->view().data();
        size_t safepoints = 0;
        context.vm().set_safepoint_callback_for_testing(
            [](void *state, ThreadState *, Value, Value *, CodeObject *,
               uint32_t, const PublishedFrameState &) {
                ++*static_cast<size_t *>(state);
            },
            &safepoints);
        Value result = mutate();
        context.vm().set_safepoint_callback_for_testing(nullptr, nullptr);
        ASSERT_FALSE(result.is_exception_marker());
        EXPECT_EQ(operation == 0 ? Value::from_smi('C') : Value::None(),
                  result);
        EXPECT_EQ(0u, safepoints);
        EXPECT_EQ(slots_before, heap.stable_allocated_slots_for_testing());
        EXPECT_EQ(immortal_bytes_before,
                  context.vm().immortal_bytes_reserved_for_testing());
        EXPECT_EQ(backing, target.extract()->view().data());
        EXPECT_EQ(64u, target.extract()->items.capacity());
        std::string expected = operation == 0   ? "AB"
                               : operation == 1 ? "AXBC"
                               : operation == 2 ? "AC"
                                                : "CBA";
        EXPECT_EQ(expected.size(), target.extract()->size());
        EXPECT_TRUE(std::equal(expected.begin(), expected.end(),
                               target.extract()->view().begin(),
                               target.extract()->view().end()));
    }
}
