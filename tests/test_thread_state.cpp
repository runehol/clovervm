#include "bytecode/code_object_builder.h"
#include "test_helpers.h"

#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "import_system/module_global.h"
#include "memory/safepoint_requests.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/owned.h"
#include "object_model/refcount.h"
#include "object_model/shape.h"
#include "object_model/shape_key.h"
#include "object_model/value_string.h"
#include "object_model/vm_array.h"
#include "object_model/vm_array_backing.h"
#include "runtime/exception_object.h"

#include <gtest/gtest.h>

#include <thread>

namespace cl
{
    static void expect_pending_exception(ThreadState *thread,
                                         const wchar_t *class_name)
    {
        ASSERT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        TValue<Exception> exception = thread->pending_exception_object();
        EXPECT_STREQ(class_name, exception.extract()
                                     ->get_shape()
                                     ->get_class()
                                     ->get_name()
                                     .extract()
                                     ->data);
    }

    struct TargetSafepointRecorder
    {
        CodeObject *target = nullptr;
        PublishedFrameState record;
        uint32_t pc_offset = 0;
    };

    static void record_target_safepoint_callback(
        void *context, ThreadState *, Value, Value *, CodeObject *code_object,
        uint32_t pc_offset, const PublishedFrameState &scan_record)
    {
        TargetSafepointRecorder *recorder =
            static_cast<TargetSafepointRecorder *>(context);
        if(code_object != recorder->target)
        {
            return;
        }
        recorder->pc_offset = pc_offset;
        recorder->record = scan_record;
    }

    static void
    begin_recording_target_safepoints(test::VmTestContext &context,
                                      TargetSafepointRecorder *recorder,
                                      CodeObject *target)
    {
        recorder->target = target;
        recorder->record = PublishedFrameState::idle(
            context.thread()->clover_frame_sentinel());
        recorder->pc_offset = 0;
        context.vm().set_fire_every_safepoint_for_testing(true);
        context.vm().set_safepoint_callback_for_testing(
            record_target_safepoint_callback, recorder);
    }

    TEST(ThreadState, PendingExceptionStartsClear)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_FALSE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::None, thread->pending_exception_kind());
    }

#if CLOVER_USE_TRACING_GC
    TEST(ThreadState, StableAllocationsOutliveTheirThread)
    {
        VirtualMachine vm;
        ThreadState *parent = vm.get_default_thread();
        ThreadState::ActivationScope active_parent(parent);
        Float *first = parent->make_object_raw<Float>(1.0);
        Float *second;
        String *text;
        RawArrayBacking *large;
        Shape *shape;
        {
            ThreadState child(&vm);
            ThreadState::ActivationScope active_child(&child);
            second = child.make_object_raw<Float>(2.0);
            text = child.make_object_raw<String>(L"stable");
            large = child.make_internal_raw<RawArrayBacking>(DefaultSlabSize);
            large->bytes[DefaultSlabSize - 1] = 42;
            shape = child.make_internal_raw<Shape>(
                TValue<ClassObject>::from_oop(vm.object_class()), nullptr, 0, 0,
                0, shape_flag(ShapeFlag::None), 0);
            shape->derive_transition(
                vm.get_or_create_interned_string_value(L"key"),
                ShapeTransitionVerb::Add);
        }

        auto &pool = vm.get_slab_pool();
        HeapObject *objects[] = {first, second, text, large, shape};
        for(auto *obj: objects)
        {
            ASSERT_TRUE(pool.contains_active_address_for_testing(obj));
            EXPECT_TRUE(heap_ptr_is_refcounted(obj));
            EXPECT_TRUE(obj->is_non_moving());
        }
        EXPECT_NE(SlabAllocator::from_object(first),
                  SlabAllocator::from_object(second));
        auto *slab = SlabAllocator::from_object(large);
        EXPECT_GT(slab->end() - slab->start(),
                  static_cast<ptrdiff_t>(DefaultSlabSize));
        EXPECT_EQ(0u, slab->stable_slot_index(reinterpret_cast<char *>(large)));
        EXPECT_EQ(2.0, second->value());
        EXPECT_STREQ(L"stable", text->data);
        EXPECT_EQ(42, large->bytes[DefaultSlabSize - 1]);
        EXPECT_EQ(1u, shape->transition_count());
        EXPECT_EQ(0u, pool.count_valid_objects_in_tracked_bump_slabs_slow());
    }
#endif

    TEST(ThreadState, AllocationLeavesZeroRefcountObjectOutOfZct)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);

        size_t zct_size_before = thread->zero_count_table_size();
        String *string = thread->make_object_raw<String>(L"zct");

        EXPECT_EQ(0, string->refcount());
        EXPECT_EQ(HeapLifecycleState::Normal, string->lifecycle_state());
        EXPECT_EQ(zct_size_before, thread->zero_count_table_size());
    }

    TEST(ThreadState, ReplacingSlotsReportsOnlyCountedLastOwners)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        auto name = context.vm().get_or_create_interned_string_value(L"attr");
        auto *cls = thread->make_internal_raw<ClassObject>(
            name, 0, context.vm().list_class(), NativeLayoutId::List);
        auto *list = thread->make_internal_raw<List>(cls);
        auto *property = thread->make_object_raw<String>(L"property");
        auto *element = thread->make_object_raw<String>(L"element");
        auto *replacement = thread->make_object_raw<String>(L"replacement");
        Value value = Value::from_oop(replacement);
        ASSERT_TRUE(
            list->set_own_property(name, Value::from_oop(property)).value());
        auto location = list->get_shape()->resolve_present_property(name);
        ValueArray<Value> cells;
        cells.push_back(Value::from_oop(element));
        ASSERT_EQ(test::expected_refcount(1), property->refcount());
        ASSERT_EQ(test::expected_refcount(1), element->refcount());

        auto *old_property =
            list->write_existing_storage_location_returning_zero_ref(location,
                                                                     value);
        auto *old_element = cells.write_slot_returning_zero_ref(0, value);
        EXPECT_EQ(UseTracingGC ? nullptr : property, old_property);
        EXPECT_EQ(UseTracingGC ? nullptr : element, old_element);
        EXPECT_EQ(value, list->read_storage_location(location));
        EXPECT_EQ(value, cells[0]);
        EXPECT_EQ(test::expected_refcount(2), replacement->refcount());
        thread->add_to_zero_count_table_if_needed(property);
        thread->add_to_zero_count_table_if_needed(element);
        EXPECT_EQ(!UseTracingGC,
                  thread->zero_count_table_contains_for_testing(property));
        EXPECT_EQ(!UseTracingGC,
                  thread->zero_count_table_contains_for_testing(element));
    }

    TEST(ThreadState, ZeroRefcountEnqueueIsUnique)
    {
        if constexpr(cl::UseTracingGC)
            GTEST_SKIP() << "Requires deferred reference counting";

        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);

        size_t zct_size_before = thread->zero_count_table_size();
        String *string = thread->make_object_raw<String>(L"zct");
        thread->add_to_zero_count_table_if_needed(string);
        ASSERT_EQ(zct_size_before + 1, thread->zero_count_table_size());

        thread->add_to_zero_count_table_if_needed(string);

        EXPECT_EQ(HeapLifecycleState::InZct, string->lifecycle_state());
        EXPECT_EQ(zct_size_before + 1, thread->zero_count_table_size());
    }

    TEST(ThreadState, DecrefToZeroDoesNotDuplicateExistingZctEntry)
    {
        if constexpr(cl::UseTracingGC)
            GTEST_SKIP() << "Requires deferred reference counting";

        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);

        size_t zct_size_before = thread->zero_count_table_size();
        String *string = thread->make_object_raw<String>(L"zct");
        thread->add_to_zero_count_table_if_needed(string);
        ASSERT_EQ(zct_size_before + 1, thread->zero_count_table_size());

        incref_heap_ptr(string);
        EXPECT_EQ(1, string->refcount());
        decref_heap_ptr(string);

        EXPECT_EQ(0, string->refcount());
        EXPECT_EQ(HeapLifecycleState::InZct, string->lifecycle_state());
        EXPECT_EQ(zct_size_before + 1, thread->zero_count_table_size());
    }

    TEST(ThreadState, AdoptReclamationStateMovesZctOwnership)
    {
        if constexpr(cl::UseTracingGC)
            GTEST_SKIP() << "Requires deferred reference counting";

        test::VmTestContext context;
        ThreadState *parent = context.thread();
        size_t parent_zct_size = parent->zero_count_table_size();
        String *string;
        SlabAllocator *slab;

        {
            ThreadState child(&context.vm());
            {
                ThreadState::ActivationScope active_child(&child);
                string = child.make_object_raw<String>(L"adopted-zct");
                child.add_to_zero_count_table_if_needed(string);
            }
            slab = SlabAllocator::from_object(string);
            ASSERT_EQ(2u, slab->slab_pin_count());
            ASSERT_TRUE(child.zero_count_table_contains_for_testing(string));

            parent->adopt_reclamation_state_from(child);

            EXPECT_EQ(0u, child.zero_count_table_size());
            EXPECT_EQ(parent_zct_size + 1, parent->zero_count_table_size());
            EXPECT_TRUE(parent->zero_count_table_contains_for_testing(string));
        }

        EXPECT_TRUE(
            context.vm().get_slab_pool().contains_active_address_for_testing(
                string));
        EXPECT_EQ(1u, slab->slab_pin_count());
        EXPECT_TRUE(parent->zero_count_table_contains_for_testing(string));
    }

    TEST(ThreadState, OwnedValueOverwriteEnqueuesReleasedObject)
    {
        if constexpr(cl::UseTracingGC)
            GTEST_SKIP() << "Requires deferred reference counting";

        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        String *old_string = thread->make_object_raw<String>(L"old-owned");
        String *new_string = thread->make_object_raw<String>(L"new-owned");
        Owned<Value> owner(Value::from_oop(old_string));
        Owned<Value> keep_new(Value::from_oop(new_string));
        ASSERT_FALSE(thread->zero_count_table_contains_for_testing(old_string));
        ASSERT_EQ(HeapLifecycleState::Normal, old_string->lifecycle_state());

        owner = Value::from_oop(new_string);

        EXPECT_EQ(0, old_string->refcount());
        EXPECT_EQ(HeapLifecycleState::InZct, old_string->lifecycle_state());
        EXPECT_TRUE(thread->zero_count_table_contains_for_testing(old_string));
        EXPECT_FALSE(thread->zero_count_table_contains_for_testing(new_string));
    }

    TEST(ThreadState, MemberValueOverwriteEnqueuesReleasedObject)
    {
        if constexpr(cl::UseTracingGC)
            GTEST_SKIP() << "Requires deferred reference counting";

        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        String *old_string = thread->make_object_raw<String>(L"old-member");
        String *new_string = thread->make_object_raw<String>(L"new-member");
        Member<Value> member(Value::from_oop(old_string));
        Owned<Value> keep_new(Value::from_oop(new_string));
        ASSERT_FALSE(thread->zero_count_table_contains_for_testing(old_string));
        ASSERT_EQ(HeapLifecycleState::Normal, old_string->lifecycle_state());

        member = Value::from_oop(new_string);

        EXPECT_EQ(0, old_string->refcount());
        EXPECT_EQ(HeapLifecycleState::InZct, old_string->lifecycle_state());
        EXPECT_TRUE(thread->zero_count_table_contains_for_testing(old_string));
        EXPECT_FALSE(thread->zero_count_table_contains_for_testing(new_string));
        member.release_ref();
    }

    TEST(ThreadState, ExactContainerShapesAreCachedForBootstrapAndNewThreads)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        Owned<TValue<List>> list(thread->make_object_value<List>());
        Owned<TValue<Tuple>> tuple(thread->make_object_value<Tuple>(0));
        EXPECT_EQ(list.extract()->get_shape(), thread->get_exact_list_shape());
        EXPECT_EQ(tuple.extract()->get_shape(),
                  thread->get_exact_tuple_shape());
        ThreadState *child = context.vm().make_new_thread();
        EXPECT_EQ(thread->get_exact_list_shape(),
                  child->get_exact_list_shape());
        EXPECT_EQ(thread->get_exact_tuple_shape(),
                  child->get_exact_tuple_shape());
        EXPECT_EQ(thread->get_exact_string_shape(),
                  child->get_exact_string_shape());
    }

    TEST(SafepointRequests, BarePollAndCollectionCoalesceUntilCleared)
    {
        SafepointRequests requests;
        EXPECT_FALSE(requests.pending());
        EXPECT_FALSE(requests.requested(SafepointAction::Collection));

        requests.request();
        EXPECT_TRUE(requests.pending());
        EXPECT_FALSE(requests.requested(SafepointAction::Collection));

        requests.request(SafepointAction::Collection);
        requests.request(SafepointAction::Collection);
        requests.request();
        EXPECT_TRUE(requests.pending());
        EXPECT_TRUE(requests.requested(SafepointAction::Collection));

        requests.clear();
        EXPECT_FALSE(requests.pending());
        EXPECT_FALSE(requests.requested(SafepointAction::Collection));
    }

    TEST(SafepointRequests, InspectAfterRequestersHaveJoined)
    {
        SafepointRequests requests;
        std::thread poll([&] { requests.request(); });
        std::thread collect(
            [&] { requests.request(SafepointAction::Collection); });
        poll.join();
        collect.join();

        EXPECT_TRUE(requests.pending());
        EXPECT_TRUE(requests.requested(SafepointAction::Collection));
        requests.clear();
        requests.request();
        EXPECT_TRUE(requests.pending());
        EXPECT_FALSE(requests.requested(SafepointAction::Collection));
    }

    TEST(ThreadState, SafepointRequestReadsVmFlag)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        // Bootstrap allocations may already have requested collection. This
        // test checks forwarding of an explicitly controlled VM flag.
        context.vm().clear_safepoint_request();
        EXPECT_FALSE(thread->safepoint_requested());

        context.vm().request_safepoint();
        EXPECT_TRUE(thread->safepoint_requested());

        context.vm().clear_safepoint_request();
        EXPECT_FALSE(thread->safepoint_requested());

        auto &requests = context.vm().safepoint_requests();
        requests.request(SafepointAction::Collection);
        EXPECT_TRUE(thread->safepoint_requested());
        context.vm().clear_safepoint_request();
        EXPECT_FALSE(requests.requested(SafepointAction::Collection));
    }

    static CodeObject *make_return_42_test_code(test::VmTestContext &context)
    {
        ThreadState::ActivationScope activation_scope(context.thread());
        TValue<String> name =
            context.vm().get_or_create_interned_string_value(L"<return-42>");
        CodeObjectBuilder builder(
            &context.vm(), nullptr,
            TValue<ModuleObject>::from_oop(context.make_test_module_object(
                name, context.vm().global_builtins_module().raw_value())),
            nullptr, name);
        builder.emit_lda_smi(0, 42).value();
        builder.emit_return(0).value();
        return builder.finalize().value();
    }

    TEST(ThreadState, CallSafepointPublishesCommittedCalleeFrame)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        CodeObject *code = make_return_42_test_code(context);
        Owned<TValue<Function>> function(thread->make_object_value<Function>(
            TValue<CodeObject>::from_oop(code),
            Optional<TValue<String>>::none()));
        TargetSafepointRecorder recorder;
        begin_recording_target_safepoints(context, &recorder, code);
        context.vm().request_safepoint();

        Value result = thread->call_clovervm_function(function.value());

        EXPECT_EQ(Value::from_smi(42), result);
        EXPECT_EQ(bytecode_length(Bytecode::Enter), recorder.pc_offset);
        EXPECT_NE(thread->clover_frame_sentinel(),
                  recorder.record.frame_pointer);
        EXPECT_EQ(function.raw_value(),
                  recorder.record.accumulator_or_not_present);
    }

    TEST(ThreadState, ReturnSafepointPublishesAccumulatorInCallerFrame)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        CodeObject *code = make_return_42_test_code(context);
        CodeObject *adapter =
            context.vm().clover_function_entry_adapter(0).value();
        TargetSafepointRecorder recorder;
        begin_recording_target_safepoints(context, &recorder, adapter);
        context.vm().request_safepoint();

        Value result = thread->run_clovervm_code_object(code);

        EXPECT_EQ(Value::from_smi(42), result);
        EXPECT_EQ(11u, recorder.pc_offset);
        EXPECT_NE(thread->clover_frame_sentinel(),
                  recorder.record.frame_pointer);
        EXPECT_EQ(Value::from_smi(42),
                  recorder.record.accumulator_or_not_present);
    }

    TEST(ThreadState, HashValueReturnsCanonicalSmiHash)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);

        Expected<TValue<SMI>> result = thread->hash_value(Value::from_smi(-1));

        ASSERT_FALSE(result.has_exception());
        EXPECT_EQ(TValue<SMI>::from_smi(-2), result.value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, HashValueCallsDunderHashAndCanonicalizesResult)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        context.vm().set_fire_every_safepoint_for_testing(true);
        context.vm().request_safepoint();
        Value pair_value = context.run_file(L"class C:\n"
                                            L"    def __hash__(self):\n"
                                            L"        return 10 ** 100\n"
                                            L"obj = C()\n"
                                            L"(obj, hash(obj))\n");
        ASSERT_FALSE(pair_value.is_exception_marker());
        ASSERT_TRUE(has_native_layout<Tuple>(pair_value));
        Tuple *pair = pair_value.get_ptr<Tuple>();
        Value expected = pair->item_unchecked(1);
        ASSERT_TRUE(expected.is_smi());

        Expected<TValue<SMI>> result =
            thread->hash_value(pair->item_unchecked(0));

        ASSERT_FALSE(result.has_exception());
        EXPECT_EQ(expected, result.value().raw_value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, HashValuePropagatesHashErrors)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    def __hash__(self):\n"
                                        L"        return 'not an int'\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(object);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"TypeError");
    }

    TEST(ThreadState, HashValuePropagatesHashExceptions)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    def __hash__(self):\n"
                                        L"        raise ValueError\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(object);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"ValueError");
    }

    TEST(ThreadState, HashValuePropagatesMissingHash)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value list = context.run_file(L"[]\n");
        ASSERT_FALSE(list.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(list);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"TypeError");
    }

    TEST(ThreadState, HashValuePropagatesDisabledHash)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    __hash__ = None\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(object);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"TypeError");
    }

    TEST(ThreadState, TestEqualUsesPythonEqualityAndTruthiness)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        context.vm().set_fire_every_safepoint_for_testing(true);
        context.vm().request_safepoint();
        Value pair_value = context.run_file(L"class Truthy:\n"
                                            L"    def __eq__(self, other):\n"
                                            L"        return 1\n"
                                            L"class Falsey:\n"
                                            L"    def __eq__(self, other):\n"
                                            L"        return 0\n"
                                            L"(Truthy(), Falsey())\n");
        ASSERT_FALSE(pair_value.is_exception_marker());
        ASSERT_TRUE(has_native_layout<Tuple>(pair_value));
        Owned<TValue<Tuple>> pair_owner(
            TValue<Tuple>::from_value_unchecked(pair_value));
        Tuple *pair = pair_owner.extract();

        Expected<bool> truthy =
            thread->test_equal(pair->item_unchecked(0), Value::None());
        ASSERT_FALSE(truthy.has_exception());
        EXPECT_TRUE(truthy.value());

        Expected<bool> falsey =
            thread->test_equal(pair->item_unchecked(1), Value::None());
        ASSERT_FALSE(falsey.has_exception());
        EXPECT_FALSE(falsey.value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, TestEqualPropagatesEqualityErrors)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    def __eq__(self, other):\n"
                                        L"        raise ValueError\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<bool> result = thread->test_equal(object, Value::None());

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"ValueError");
    }

    TEST(ThreadState, TestEqualAcceptsDefaultObjectTruthiness)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class Result:\n"
                                        L"    pass\n"
                                        L"class C:\n"
                                        L"    def __eq__(self, other):\n"
                                        L"        return Result()\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<bool> result = thread->test_equal(object, Value::None());

        ASSERT_FALSE(result.has_exception());
        EXPECT_TRUE(result.value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, ExceptionFactoriesDistinguishNoArgsFromEmptyString)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<ClassObject> cls = TValue<ClassObject>::from_oop(
            thread->class_for_builtin_name(L"ValueError"));
        Owned<TValue<Exception>> empty(
            make_exception_object_no_args(thread, cls));
        Owned<TValue<Exception>> explicit_empty(
            make_exception_object_with_string(thread, cls, L""));
        EXPECT_TRUE(empty.extract()->args.extract()->empty());
        ASSERT_EQ(1u, explicit_empty.extract()->args.extract()->size());
        EXPECT_STREQ(L"", explicit_empty.extract()
                              ->args.extract()
                              ->item_unchecked(0)
                              .get_ptr<String>()
                              ->data);
        EXPECT_FALSE(thread->has_pending_exception());
        EXPECT_EQ(cls.extract(), empty.extract()->get_shape()->get_class());
    }

    TEST(ThreadState, ExceptionFactoryKeepsArgumentsWithoutConvertingThem)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<ClassObject> cls = TValue<ClassObject>::from_oop(
            thread->class_for_builtin_name(L"ValueError"));
        Owned<TValue<Tuple>> args(thread->make_object_value<Tuple>(2));
        args.extract()->initialize_item_unchecked(
            0, interned_string(L"bad").raw_value());
        args.extract()->initialize_item_unchecked(1, Value::from_smi(42));
        Owned<TValue<Exception>> exception(
            make_exception_object(thread, cls, args.value()));
        EXPECT_EQ(args.value(), exception.extract()->args.value());
        Value text = exception_args_to_string(thread, exception.value());
        ASSERT_FALSE(text.is_exception_marker());
        EXPECT_STREQ(L"('bad', 42)", text.get_ptr<String>()->data);
        Value representation = value_to_repr_string(exception.raw_value());
        ASSERT_FALSE(representation.is_exception_marker());
        EXPECT_STREQ(L"ValueError('bad', 42)",
                     representation.get_ptr<String>()->data);
        Owned<TValue<Exception>> single(
            make_exception_object_with_arg(thread, cls, Value::from_smi(7)));
        ASSERT_EQ(1u, single.extract()->args.extract()->size());
        EXPECT_EQ(Value::from_smi(7),
                  single.extract()->args.extract()->item_unchecked(0));
        text = exception_args_to_string(thread, single.value());
        ASSERT_FALSE(text.is_exception_marker());
        EXPECT_STREQ(L"7", text.get_ptr<String>()->data);
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, GenericExceptionFactorySelectsStopIterationLayout)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<ClassObject> cls = TValue<ClassObject>::from_oop(
            thread->class_for_native_layout(NativeLayoutId::StopIteration));
        Owned<TValue<Exception>> empty(
            make_exception_object_no_args(thread, cls));
        Owned<TValue<Exception>> none(
            make_exception_object_with_arg(thread, cls, Value::None()));
        Owned<TValue<Exception>> number(
            make_exception_object_with_arg(thread, cls, Value::from_smi(42)));
        ASSERT_TRUE(has_native_layout<StopIterationObject>(empty.raw_value()));
        ASSERT_TRUE(has_native_layout<StopIterationObject>(none.raw_value()));
        ASSERT_TRUE(has_native_layout<StopIterationObject>(number.raw_value()));
        EXPECT_TRUE(empty.extract()->args.extract()->empty());
        EXPECT_EQ(1u, none.extract()->args.extract()->size());
        EXPECT_EQ(Value::None(),
                  empty.raw_value().get_ptr<StopIterationObject>()->value);
        EXPECT_EQ(Value::None(),
                  none.raw_value().get_ptr<StopIterationObject>()->value);
        EXPECT_EQ(Value::from_smi(42),
                  number.raw_value().get_ptr<StopIterationObject>()->value);
    }

    TEST(ThreadState, ExceptionFormattingRestoresCompactPendingState)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        (void)thread->set_pending_stop_iteration_no_value();
        EXPECT_EQ(L"StopIteration", format_pending_python_exception(thread));
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_TRUE(thread->pending_stop_iteration_value().is_not_present());
        (void)thread->set_pending_stop_iteration_value(Value::None());
        EXPECT_EQ(L"StopIteration: None",
                  format_pending_python_exception(thread));
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_EQ(Value::None(), thread->pending_stop_iteration_value());
        (void)thread->set_pending_stop_iteration_value(Value::from_smi(42));
        EXPECT_EQ(L"StopIteration: 42",
                  format_pending_python_exception(thread));
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_EQ(Value::from_smi(42), thread->pending_stop_iteration_value());
    }

    TEST(ThreadState, PendingExceptionObjectStoresTypedObject)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *base_exception =
            context.vm().class_for_native_layout(NativeLayoutId::Exception);
        ThreadState::ActivationScope active_thread(thread);
        TValue<Exception> exception = make_exception_object_with_string(
            thread, TValue<ClassObject>::from_oop(base_exception), L"boom");

        EXPECT_TRUE(thread->set_pending_exception_object(exception)
                        .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        EXPECT_EQ(exception, thread->pending_exception_object());
    }

    TEST(ThreadState, PendingStopIterationNoValueUsesNotPresent)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_TRUE(thread->set_pending_stop_iteration_no_value()
                        .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_TRUE(thread->pending_stop_iteration_value().is_not_present());
    }

    TEST(ThreadState, PendingStopIterationValueDistinguishesNone)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_TRUE(thread->set_pending_stop_iteration_value(Value::None())
                        .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_EQ(Value::None(), thread->pending_stop_iteration_value());
        EXPECT_FALSE(thread->pending_stop_iteration_value().is_not_present());
    }

    TEST(ThreadState, ClearPendingExceptionResetsState)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_TRUE(
            thread->set_pending_stop_iteration_value(Value::from_smi(42))
                .is_exception_marker());
        thread->clear_pending_exception();

        EXPECT_FALSE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::None, thread->pending_exception_kind());
    }

    TEST(ThreadState, PendingExceptionStringCreatesExceptionObject)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *base_exception =
            context.vm().class_for_native_layout(NativeLayoutId::Exception);
        ThreadState::ActivationScope active_thread(thread);

        EXPECT_TRUE(
            thread
                ->set_pending_exception_string(
                    TValue<ClassObject>::from_oop(base_exception), L"boom")
                .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        TValue<Exception> exception = thread->pending_exception_object();
        EXPECT_EQ(base_exception,
                  exception.extract()->get_shape()->get_class());
        EXPECT_STREQ(
            L"boom",
            cl::test::native_exception_message(exception).extract()->data);
    }

    TEST(ThreadState, StopIterationObjectStoresValueSlot)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *stop_iteration =
            context.vm().class_for_native_layout(NativeLayoutId::StopIteration);
        ThreadState::ActivationScope active_thread(thread);

        TValue<StopIterationObject> exception =
            make_stop_iteration_object_with_value(
                thread, TValue<ClassObject>::from_oop(stop_iteration),
                Value::from_smi(42));

        EXPECT_EQ(Value::from_smi(42), exception.extract()->value);
        ASSERT_EQ(1u, exception.extract()->args.extract()->size());
        EXPECT_EQ(Value::from_smi(42),
                  exception.extract()->args.extract()->item_unchecked(0));
        TValue<Exception> base_exception =
            TValue<Exception>::from_value_assumed(exception.raw_value());
        EXPECT_EQ(exception.raw_value(), base_exception.raw_value());
    }

    TEST(ThreadState, StopIterationObjectDefaultsValueToNone)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *stop_iteration =
            context.vm().class_for_native_layout(NativeLayoutId::StopIteration);
        ThreadState::ActivationScope active_thread(thread);

        TValue<StopIterationObject> exception =
            make_stop_iteration_object_no_value(
                thread, TValue<ClassObject>::from_oop(stop_iteration));

        EXPECT_TRUE(exception.extract()->value.value().is_none());
        EXPECT_TRUE(exception.extract()->args.extract()->empty());
    }

    TEST(ThreadState, StopIterationObjectPreservesExplicitNoneArgument)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<StopIterationObject> exception =
            make_stop_iteration_object_with_value(
                thread,
                TValue<ClassObject>::from_oop(thread->class_for_native_layout(
                    NativeLayoutId::StopIteration)),
                Value::None());
        EXPECT_TRUE(exception.extract()->value.value().is_none());
        ASSERT_EQ(1u, exception.extract()->args.extract()->size());
        EXPECT_EQ(Value::None(),
                  exception.extract()->args.extract()->item_unchecked(0));
    }

    TEST(ThreadState, ShapeKeyMapsPointerAndInlineValues)
    {
        test::VmTestContext context;
        TValue<String> string =
            context.vm().get_or_create_interned_string_value(L"value");

        EXPECT_EQ(string.extract()->get_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(string.raw_value())));
        EXPECT_EQ(context.vm().smi_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(Value::from_smi(42))));
        EXPECT_EQ(
            context.vm().bool_shape(),
            context.vm().shape_for_key(ShapeKey::from_value(Value::True())));
        EXPECT_EQ(
            context.vm().bool_shape(),
            context.vm().shape_for_key(ShapeKey::from_value(Value::False())));
        EXPECT_EQ(
            context.vm().none_shape(),
            context.vm().shape_for_key(ShapeKey::from_value(Value::None())));
        EXPECT_EQ(context.vm().not_implemented_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(Value::NotImplemented())));
        EXPECT_EQ(context.vm().ellipsis_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(Value::Ellipsis())));

        EXPECT_EQ(ShapeKey::from_value(Value::True()),
                  ShapeKey::from_value(Value::False()));
        EXPECT_NE(ShapeKey::from_value(Value::None()),
                  ShapeKey::from_value(Value::NotImplemented()));
        EXPECT_NE(ShapeKey::from_value(Value::NotImplemented()),
                  ShapeKey::from_value(Value::Ellipsis()));
    }

    TEST(ThreadState, ClassOfValueMapsPointerAndInlineValues)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        TValue<String> string =
            context.vm().get_or_create_interned_string_value(L"value");

        EXPECT_EQ(context.vm().str_class(),
                  thread->class_of_value(string.raw_value()));
        EXPECT_EQ(context.vm().int_class(),
                  thread->class_of_value(Value::from_smi(42)));
        EXPECT_EQ(context.vm().bool_class(),
                  thread->class_of_value(Value::True()));
        EXPECT_EQ(context.vm().bool_class(),
                  thread->class_of_value(Value::False()));
        EXPECT_EQ(context.vm().none_type_class(),
                  thread->class_of_value(Value::None()));
        EXPECT_EQ(context.vm().not_implemented_type_class(),
                  thread->class_of_value(Value::NotImplemented()));
        EXPECT_EQ(context.vm().ellipsis_type_class(),
                  thread->class_of_value(Value::Ellipsis()));
    }

    TEST(ThreadState, ShapeOfValueMapsPointerAndInlineValues)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        TValue<String> string =
            context.vm().get_or_create_interned_string_value(L"value");

        EXPECT_EQ(string.extract()->get_shape(),
                  thread->shape_of_value(string.raw_value()));
        EXPECT_EQ(context.vm().smi_shape(),
                  thread->shape_of_value(Value::from_smi(42)));
        EXPECT_EQ(context.vm().int_class(),
                  thread->shape_of_value(Value::from_smi(42))->get_class());
        EXPECT_EQ(context.vm().bool_shape(),
                  thread->shape_of_value(Value::True()));
        EXPECT_EQ(context.vm().bool_shape(),
                  thread->shape_of_value(Value::False()));
        EXPECT_EQ(context.vm().bool_class(),
                  thread->shape_of_value(Value::True())->get_class());
        EXPECT_EQ(context.vm().none_shape(),
                  thread->shape_of_value(Value::None()));
        EXPECT_EQ(context.vm().none_type_class(),
                  thread->shape_of_value(Value::None())->get_class());
        EXPECT_EQ(context.vm().not_implemented_shape(),
                  thread->shape_of_value(Value::NotImplemented()));
        EXPECT_EQ(context.vm().not_implemented_type_class(),
                  thread->shape_of_value(Value::NotImplemented())->get_class());
        EXPECT_EQ(context.vm().ellipsis_shape(),
                  thread->shape_of_value(Value::Ellipsis()));
        EXPECT_EQ(context.vm().ellipsis_type_class(),
                  thread->shape_of_value(Value::Ellipsis())->get_class());

        TValue<String> dunder_class_name = context.vm().dunder_class_name();
        Shape *inline_shapes[] = {
            context.vm().smi_shape(), context.vm().bool_shape(),
            context.vm().none_shape(), context.vm().not_implemented_shape(),
            context.vm().ellipsis_shape()};
        for(Shape *shape: inline_shapes)
        {
            ASSERT_EQ(1u, shape->property_count());
            EXPECT_EQ(1u, shape->present_count());
            EXPECT_EQ(0, shape->get_next_slot_index());
            DescriptorLookup lookup =
                shape->lookup_descriptor_including_latent(dunder_class_name);
            ASSERT_TRUE(lookup.is_present());
            EXPECT_FALSE(lookup.storage_location().is_found());
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::ReadOnly));
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::StableSlot));
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::SpecialRead));
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::SpecialMutate));
            EXPECT_EQ(DescriptorSpecialKind::ShapeClass,
                      lookup.info.special_kind());
        }
    }

    TEST(ThreadState, CanonicalBuiltinRegistryIncludesPublicAndInternalClasses)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation(context.thread());
        ModuleObject *builtins =
            context.vm().global_builtins_module().extract();
        Shape *shape = builtins->get_shape();
        size_t class_count = 0;
        for(uint32_t idx = 0; idx < shape->property_count(); ++idx)
        {
            TValue<String> name = shape->get_property_name(idx);
            Value value = builtins->get_own_property(name);
            if(has_native_layout<ClassObject>(value))
            {
                ++class_count;
                name = value.get_ptr<ClassObject>()->get_name();
                EXPECT_EQ(value.get_ptr<ClassObject>(),
                          context.vm().builtin_class_by_name(name));
                EXPECT_EQ(value.get_ptr<ClassObject>(),
                          context.thread()->class_for_builtin_name(
                              name.extract()->data));
            }
        }
        EXPECT_GT(class_count, 20u);
        for(ClassObject *cls:
            {context.vm().none_type_class(),
             context.vm().not_implemented_type_class(),
             context.vm().ellipsis_type_class(), context.vm().slotdict_class()})
        {
            EXPECT_TRUE(
                builtins->get_own_property(cls->get_name()).is_not_present());
            EXPECT_EQ(cls, context.vm().builtin_class_by_name(cls->get_name()));
            EXPECT_EQ(cls, context.thread()->class_for_builtin_name(
                               cls->get_name().extract()->data));
        }
        for(size_t idx = 1; idx < static_cast<size_t>(NativeLayoutId::Count);
            ++idx)
        {
            ClassObject *cls = context.vm().class_for_native_layout(
                static_cast<NativeLayoutId>(idx));
            if(cls != nullptr)
            {
                EXPECT_EQ(cls,
                          context.vm().builtin_class_by_name(cls->get_name()));
            }
        }
    }

    TEST(ThreadState, CanonicalExceptionLookupIgnoresRebindingAndDeletion)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation(context.thread());
        ModuleObject *builtins =
            context.vm().global_builtins_module().extract();
        TValue<String> name =
            context.vm().get_or_create_interned_string_value(L"TypeError");
        ClassObject *canonical =
            context.thread()->class_for_builtin_name(L"TypeError");
        for(Value replacement: {Value::None(), Value::from_smi(7),
                                Value::from_oop(context.vm().int_class())})
        {
            ASSERT_TRUE(builtins->set_own_property(name, replacement).value());
            EXPECT_EQ(canonical,
                      context.thread()->class_for_builtin_name(L"TypeError"));
            EXPECT_TRUE(context.thread()
                            ->set_pending_builtin_exception_string(
                                L"TypeError", L"native failure")
                            .is_exception_marker());
            EXPECT_EQ(canonical, context.thread()
                                     ->pending_exception_object()
                                     .extract()
                                     ->get_shape()
                                     ->get_class());
            context.thread()->clear_pending_exception();
        }
        ASSERT_TRUE(delete_module_global(builtins, name));
        EXPECT_EQ(canonical,
                  context.thread()->class_for_builtin_name(L"TypeError"));
        EXPECT_TRUE(context.thread()
                        ->set_pending_builtin_exception_none(L"TypeError")
                        .is_exception_marker());
        EXPECT_EQ(canonical, context.thread()
                                 ->pending_exception_object()
                                 .extract()
                                 ->get_shape()
                                 ->get_class());
        context.thread()->clear_pending_exception();
    }
}  // namespace cl
