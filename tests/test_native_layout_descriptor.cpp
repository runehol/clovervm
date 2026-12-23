#include "api/extension_handle.h"
#include "builtin_types/bigint.h"
#include "builtin_types/bytes.h"
#include "builtin_types/dict.h"
#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/list_iterator.h"
#include "builtin_types/module_object.h"
#include "builtin_types/range_iterator.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "builtin_types/tuple_iterator.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "gc_test_helpers.h"
#include "memory/native_layout_descriptor.h"
#include "memory/slab_pool.h"
#include "native_handle_test_helpers.h"
#include "object_model/cell.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/instance.h"
#include "object_model/object.h"
#include "object_model/overflow_slots.h"
#include "object_model/shape.h"
#include "object_model/slot_dict.h"
#include "object_model/validity_cell.h"
#include "object_model/vm_array.h"
#include "object_model/vm_array_backing.h"
#include "object_model/weak_validity_cell_array.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <span>

using namespace cl;

namespace
{
    class UnregisteredList : public List
    {
    };
    static_assert(!IsRegisteredNativeLayout<UnregisteredList>::value);
    static_assert(Float::mobility == Mobility::Movable);
    static_assert(CodeObject::mobility == Mobility::Stable);
    static_assert(jit::JitCodeObject::mobility == Mobility::Stable);
    static_assert(Shape::mobility == Mobility::Stable);
    static_assert(HandleChunk::mobility == Mobility::Stable);

    class CustomScannerTestObject : public HeapObject
    {
    public:
        template <typename Visitor> void visit_custom_strong_slots(Visitor &&)
        {
        }
        CL_DECLARE_CUSTOM_STRONG_SLOTS(CustomScannerTestObject);
    };

    class StaticSpanWithDestroyTestObject : public HeapObject
    {
    public:
        static void destroy(HeapObject *) {}
        template <typename Visitor> void visit_custom_strong_slots(Visitor &&)
        {
        }
        static void visit_weak_reference_units(HeapObject *, WeakUnitVisitor) {}

        CL_DECLARE_EMPTY_VALUE_SPAN(StaticSpanWithDestroyTestObject);
        CL_DECLARE_NATIVE_DESTROY(StaticSpanWithDestroyTestObject, destroy);
        CL_DECLARE_VISIT_WEAK_UNITS(StaticSpanWithDestroyTestObject,
                                    visit_weak_reference_units);
    };

    struct TwoValueCells
    {
        Value first;
        Value second;
    };

    template <typename T> void expect_unified_registered_descriptor()
    {
        namespace detail = native_layout_descriptor_detail;
        SCOPED_TRACE(detail::NativeLayoutTraits<T::native_layout>::cpp_name);
        const NativeLayoutDescriptor &descriptor =
            native_layout_descriptor_for(T::native_layout);
        const auto &table_entry =
            detail::native_layout_descriptors[detail::native_layout_index(
                T::native_layout)];
        EXPECT_EQ(&table_entry, &descriptor);

        // Compare every field with the unchanged type-directed builders, not
        // just the combined table's own traits or completeness predicate.
        constexpr ReferenceDescriptor references =
            detail::NativeLayoutReferenceDescriptorBuilder<T>::build();
        EXPECT_EQ(references.kind, descriptor.references.kind);
        EXPECT_EQ(references.count_offset_words,
                  descriptor.references.count_offset_words);
        EXPECT_EQ(references.static_reference_count,
                  descriptor.references.static_reference_count);
        EXPECT_EQ(references.value_offset_words,
                  descriptor.references.value_offset_words);
        EXPECT_EQ(references.count_multiplier,
                  descriptor.references.count_multiplier);
        EXPECT_EQ(references.additional_reference_count,
                  descriptor.references.additional_reference_count);
        EXPECT_EQ(detail::native_destroy_function<T>(), descriptor.destroy);
        EXPECT_EQ(references.has_custom_strong_slots,
                  descriptor.references.has_custom_strong_slots);
        EXPECT_EQ(references.visit_weak_units,
                  descriptor.references.visit_weak_units);

        constexpr ObjectSizeDescriptor object_size =
            detail::NativeLayoutObjectSizeDescriptorBuilder<T>::build();
        EXPECT_EQ(object_size.kind, descriptor.object_size.kind);
        EXPECT_EQ(object_size.static_size_in_bytes,
                  descriptor.object_size.static_size_in_bytes);
        EXPECT_EQ(object_size.custom_size_in_bytes,
                  descriptor.object_size.custom_size_in_bytes);
        EXPECT_EQ(detail::native_copy_size_function<T>(),
                  descriptor.custom_copy_size_in_bytes);
    }

    template <typename T> void expect_static_native_layout_descriptor()
    {
        const ReferenceDescriptor &references =
            native_layout_descriptor_for(T::native_layout).references;

        EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
        EXPECT_EQ(T::native_value_offset_in_words(),
                  references.value_offset_words);
        EXPECT_EQ(T::native_static_reference_count(),
                  references.static_reference_count);
        EXPECT_EQ(nullptr,
                  native_layout_descriptor_for(T::native_layout).destroy);
        EXPECT_FALSE(references.has_custom_strong_slots);
        EXPECT_EQ(nullptr, references.visit_weak_units);

        const ObjectSizeDescriptor &object_size =
            native_layout_descriptor_for(T::native_layout).object_size;

        EXPECT_EQ(ObjectSizeKind::StaticSize, object_size.kind);
        EXPECT_EQ(sizeof(T), object_size.static_size_in_bytes);
    }
}  // namespace

TEST(NativeLayoutDescriptor, ListUsesNativeStaticReferenceDescriptor)
{
    expect_static_native_layout_descriptor<List>();
}

TEST(NativeLayoutDescriptor, UnifiedTablePreservesEveryRegisteredLayout)
{
#define CL_EXPECT_UNIFIED_DESCRIPTOR(type)                                     \
    static_assert(IsRegisteredNativeLayout<type>::value);                      \
    expect_unified_registered_descriptor<type>()
    CL_NATIVE_LAYOUT_REGISTRY(CL_EXPECT_UNIFIED_DESCRIPTOR);
#undef CL_EXPECT_UNIFIED_DESCRIPTOR
}

TEST(NativeLayoutDescriptor, LayoutInfoCopiesCompleteFixedObject)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Float *object = context.thread()->make_object_raw<Float>(1.5);
    NativeLayoutInfo info = native_layout_info(object);
    EXPECT_EQ(sizeof(Float), info.allocated_size);
    EXPECT_EQ(sizeof(Float), info.copy_size);
    ASSERT_TRUE(info.strong_span.has_value());
    EXPECT_EQ(Float::native_value_offset_in_words(),
              info.strong_span->value_offset_words);
    EXPECT_EQ(Float::native_static_reference_count(),
              info.strong_span->value_count);
    EXPECT_EQ(nullptr, native_layout_descriptor_for(Float::native_layout)
                           .custom_copy_size_in_bytes);
}

TEST(NativeLayoutDescriptor, LayoutInfoKeepsCustomScanningDistinctFromEmpty)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    CodeObject *code = context.compile_file(L"a = 1\n");
    ASSERT_NE(nullptr, code);
    NativeLayoutInfo info = native_layout_info(code);
    EXPECT_EQ(sizeof(CodeObject), info.allocated_size);
    EXPECT_EQ(sizeof(CodeObject), info.copy_size);
    EXPECT_FALSE(info.strong_span.has_value());
    EXPECT_TRUE(native_layout_descriptor_for(CodeObject::native_layout)
                    .references.has_custom_strong_slots);
}

TEST(NativeLayoutDescriptor, LayoutInfoRawBackingCopiesAllReservedBytes)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    CodeObject *code = context.compile_file(L"pass");
    ASSERT_NE(nullptr, code);
    auto &remap = code->function_keyword_remap;
    remap.add(context.thread(), code, code->name.value(), 42);
    auto &array = remap.keyword_bindable_parameter_indexes;
    array.reserve(context.thread(), code, 64);
    // Follow the owner slot to the real live backing without constructing or
    // reading any of the spare raw elements.
    HeapObject *backing = nullptr;
    array.visit_strong_reference_slots(
        [&](HeapReferenceSlot slot) { backing = slot.load_pointer(); });
    ASSERT_NE(nullptr, backing);
    NativeLayoutInfo info = native_layout_info(backing);
    EXPECT_EQ(RawArrayBacking::allocation_size_for(64 * sizeof(uint16_t)),
              info.allocated_size);
    EXPECT_EQ(info.allocated_size, info.copy_size);
    ASSERT_TRUE(info.strong_span.has_value());
    EXPECT_EQ(0u, info.strong_span->value_count);
    EXPECT_EQ(42u, array[0]);
}

TEST(NativeLayoutDescriptor,
     DictBackingCopiesBucketsButTracesOnlyInitializedEntries)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation_scope(thread);
    StackHeapRoot<Dict> dict(thread, thread->make_object_raw<Dict>(thread));
    StackRoot<TValue<String>> key(thread,
                                  thread->make_object_value<String>(L"key"));
    HeapObject *storage = nullptr;
    visit_strong_reference_slots(dict.get(), [&](HeapReferenceSlot slot) {
        auto *target = slot.load_pointer();
        if(target && target->native_layout_id() == NativeLayoutId::DictBacking)
            storage = target;
    });
    ASSERT_NE(nullptr, storage);
    auto check = [&](size_t count) {
        auto info = native_layout_info(storage);
        EXPECT_EQ(DictBacking::allocation_size_for(16), info.allocated_size);
        EXPECT_EQ(info.allocated_size, info.copy_size);
        ASSERT_TRUE(info.strong_span.has_value());
        EXPECT_EQ(3 * count, info.strong_span->value_count);
        size_t visited = 0;
        visit_strong_reference_slots(storage,
                                     [&](HeapReferenceSlot) { ++visited; });
        EXPECT_EQ(3 * count, visited);
    };
    check(0);
    dict->string_keyed_insert(thread, key.value(), Value::from_smi(1));
    check(1);
    EXPECT_EQ(Value::None(), dict->string_keyed_delete(thread, key.value()));
    check(1);
    dict->string_keyed_insert(thread, key.value(), Value::from_smi(2));
    check(2);
    dict->clear();
    check(0);
}

TEST(NativeLayoutDescriptor, LayoutInfoEmptyRawBackingPreservesItsFullExtent)
{
    RawArrayBacking backing(0);
    NativeLayoutInfo info = native_layout_info(&backing);
    EXPECT_EQ(RawArrayBacking::allocation_size_for(0), info.allocated_size);
    EXPECT_EQ(info.allocated_size, info.copy_size);
    ASSERT_TRUE(info.strong_span.has_value());
    EXPECT_EQ(0u, info.strong_span->value_count);
}

TEST(NativeLayoutDescriptor,
     BytesExtentIncludesPayloadButStrongSpanStopsBeforeIt)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    constexpr uint8_t payload[17] = {0xff};
    for(size_t length: {size_t{0}, size_t{1}, sizeof(payload)})
    {
        SCOPED_TRACE(length);
        auto *bytes = context.thread()->make_object_raw<Bytes>(
            std::span<const uint8_t>(payload, length));
        NativeLayoutInfo info = native_layout_info(bytes);
        // sizeof(Bytes) already includes one byte even for an empty payload.
        size_t expected = sizeof(Bytes) + (length == 0 ? 0 : length - 1);
        EXPECT_EQ(expected, info.allocated_size);
        EXPECT_EQ(expected, info.copy_size);
        ASSERT_TRUE(info.strong_span.has_value());
        EXPECT_EQ(Object::native_value_offset_in_words(),
                  info.strong_span->value_offset_words);
        EXPECT_EQ(Object::native_static_reference_count() + 1,
                  info.strong_span->value_count);
    }
}

TEST(NativeLayoutDescriptor, LayoutInfoTupleExcludesOnlyUnusedPlaceholder)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    for(size_t count: {size_t{0}, size_t{1}, size_t{3}})
    {
        Tuple *tuple = context.thread()->make_object_raw<Tuple>(count);
        NativeLayoutInfo info = native_layout_info(tuple);
        EXPECT_EQ(Tuple::allocation_size_for(count), info.allocated_size);
        EXPECT_EQ(info.allocated_size - (count == 0 ? sizeof(Value) : 0),
                  info.copy_size);
        ASSERT_TRUE(info.strong_span.has_value());
        EXPECT_EQ(Tuple::native_additional_reference_count() + count,
                  info.strong_span->value_count);
    }
}

TEST(NativeLayoutDescriptor, LayoutInfoOverflowPreservesInitializedCapacity)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    for(uint32_t capacity: {0u, 1u, 5u})
    {
        OverflowSlots *slots =
            context.thread()->make_internal_raw<OverflowSlots>(0, capacity);
        NativeLayoutInfo info = native_layout_info(slots);
        EXPECT_EQ(OverflowSlots::allocation_size_for(capacity),
                  info.allocated_size);
        EXPECT_EQ(info.allocated_size - (capacity == 0 ? sizeof(Value) : 0),
                  info.copy_size);
        ASSERT_TRUE(info.strong_span.has_value());
        EXPECT_EQ(capacity, info.strong_span->value_count);
        // Logical size is zero, but every capacity cell was initialized.
        for(uint32_t index = 0; index < capacity; ++index)
        {
            EXPECT_TRUE(slots->get(index).is_not_present());
        }
    }
}

TEST(NativeLayoutDescriptor, LayoutInfoReferenceBackingsPreserveWideCounts)
{
    for(size_t count: {size_t{0}, size_t{1}, size_t{5}, size_t{UINT32_MAX} + 1})
    {
        // Querying a layout reads count/header fields only. Large-count cases
        // do not allocate or inspect the claimed payload, as in span tests.
        ValueArrayBacking values(count);
        WeakValidityCellArrayBacking pointers(count);
        for(HeapObject *backing: {static_cast<HeapObject *>(&values),
                                  static_cast<HeapObject *>(&pointers)})
        {
            NativeLayoutInfo info = native_layout_info(backing);
            EXPECT_EQ(object_size_in_bytes(backing), info.allocated_size);
            EXPECT_EQ(info.allocated_size - (count == 0 ? sizeof(Value) : 0),
                      info.copy_size);
            ASSERT_TRUE(info.strong_span.has_value());
            EXPECT_EQ(backing == &values ? count : 0u,
                      info.strong_span->value_count);
        }
    }
}

TEST(NativeLayoutDescriptor, UnifiedCompletenessChecksBothPartsAndCustomScanner)
{
    namespace detail = native_layout_descriptor_detail;
    auto descriptors = detail::native_layout_descriptors;
    size_t index = detail::native_layout_index(NativeLayoutId::Float);
    NativeLayoutDescriptor original = descriptors[index];
    EXPECT_TRUE(
        detail::native_layout_descriptor_table_is_complete(descriptors));

    descriptors[index].object_size = ObjectSizeDescriptor::custom(nullptr);
    EXPECT_FALSE(
        detail::native_layout_descriptor_table_is_complete(descriptors));
    descriptors[index] = original;
    descriptors[index].references = ReferenceDescriptor::custom();
    EXPECT_FALSE(
        detail::native_layout_descriptor_table_is_complete(descriptors));
    descriptors[index].references.has_custom_strong_slots = true;
    EXPECT_TRUE(
        detail::native_layout_descriptor_table_is_complete(descriptors));
}

#ifndef NDEBUG
TEST(NativeLayoutDescriptor, UnifiedLookupRejectsInvalidTestOnlyAndOutOfRange)
{
    EXPECT_DEATH((void)native_layout_descriptor_for(NativeLayoutId::Invalid),
                 "native_layout");
    EXPECT_DEATH((void)native_layout_descriptor_for(NativeLayoutId::TestOnly),
                 "native_layout_descriptor_is_valid");
    EXPECT_DEATH((void)native_layout_descriptor_for(NativeLayoutId::Count),
                 "native_layout_index");
}
#endif

TEST(NativeLayoutDescriptor, CustomScannerDeclarationBuildsDescriptor)
{
    const ReferenceDescriptor references =
        native_layout_descriptor_detail::NativeLayoutReferenceDescriptorBuilder<
            CustomScannerTestObject>::build();

    EXPECT_EQ(ReferenceKind::Custom, references.kind);
    EXPECT_TRUE(references.has_custom_strong_slots);
    EXPECT_EQ(nullptr, native_layout_descriptor_detail::native_destroy_function<
                           CustomScannerTestObject>());
}

TEST(NativeLayoutDescriptor,
     OrdinarySpanCanHaveIndependentScanningAndDestruction)
{
    const ReferenceDescriptor references =
        native_layout_descriptor_detail::NativeLayoutReferenceDescriptorBuilder<
            StaticSpanWithDestroyTestObject>::build();

    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(StaticSpanWithDestroyTestObject::destroy,
              native_layout_descriptor_detail::native_destroy_function<
                  StaticSpanWithDestroyTestObject>());
    EXPECT_TRUE(references.has_custom_strong_slots);
    EXPECT_EQ(StaticSpanWithDestroyTestObject::visit_weak_reference_units,
              references.visit_weak_units);
}

TEST(NativeLayoutDescriptor, ResolvesOrdinaryStaticReferenceSpan)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Float *object = context.thread()->make_object_raw<Float>(1.5);
    auto span = resolve_ordinary_reference_span(
        object, native_layout_descriptor_for(Float::native_layout).references);

    ASSERT_TRUE(span.has_value());
    EXPECT_EQ(Object::native_value_offset_in_words(), span->value_offset_words);
    EXPECT_EQ(Object::native_static_reference_count(), span->value_count);
}

TEST(NativeLayoutDescriptor, EmptyOrdinarySpanIsSupported)
{
    RawArrayBacking backing(0);
    auto span = resolve_ordinary_reference_span(
        &backing, native_layout_descriptor_for(RawArrayBacking::native_layout)
                      .references);

    ASSERT_TRUE(span.has_value());
    EXPECT_EQ(0u, span->value_offset_words);
    EXPECT_EQ(0u, span->value_count);
}

TEST(NativeLayoutDescriptor, OrdinarySpanPreservesLargeStartingOffset)
{
    // Resolve metadata only; no storage at this offset needs to be accessed.
    HeapObject header(NativeLayoutId::TestOnly);
    uint64_t offset = uint64_t{UINT32_MAX} + 1;
    ReferenceDescriptor descriptor =
        ReferenceDescriptor::static_span(offset, 0);
    auto span = resolve_ordinary_reference_span(&header, descriptor);

    ASSERT_TRUE(span.has_value());
    EXPECT_EQ(offset, span->value_offset_words);
    EXPECT_EQ(0u, span->value_count);
}

TEST(NativeLayoutDescriptor, ResolvesSmiReferenceCountWithoutNarrowing)
{
    // The query reads only the stored count, not the unallocated trailing
    // cells.
    uint64_t count = uint64_t{UINT32_MAX} + 1;
    ValueArrayBacking backing(count);
    auto span = resolve_ordinary_reference_span(
        &backing, native_layout_descriptor_for(ValueArrayBacking::native_layout)
                      .references);

    ASSERT_TRUE(span.has_value());
    EXPECT_EQ(ValueArrayBacking::native_value_offset_in_words(),
              span->value_offset_words);
    EXPECT_EQ(count, span->value_count);
}

TEST(NativeLayoutDescriptor, CustomScannerDoesNotResolveAsAnEmptySpan)
{
    for(NativeLayoutId layout:
        {NativeLayoutId::CodeObject, NativeLayoutId::Shape,
         NativeLayoutId::JitCodeObject})
    {
        SCOPED_TRACE(static_cast<uint32_t>(layout));
        // Custom handling must not inspect payload fields or run a deallocator.
        HeapObject header(layout);
        EXPECT_FALSE(
            resolve_ordinary_reference_span(
                &header, native_layout_descriptor_for(layout).references)
                .has_value());
    }
}

TEST(NativeLayoutDescriptor,
     ListNativeReferenceCountIncludesInheritedObjectCells)
{
    EXPECT_EQ(Object::native_static_reference_count() +
                  ValueArray<Value>::embedded_value_count,
              List::native_static_reference_count());
}

TEST(NativeLayoutDescriptor, ObjectCarriesSharedOverflowStorage)
{
    EXPECT_TRUE(native_layout_has_inline_slots(NativeLayoutId::Instance));
    EXPECT_TRUE(native_layout_has_inline_slots(NativeLayoutId::ClassObject));
    EXPECT_TRUE(native_layout_has_inline_slots(NativeLayoutId::Function));
    EXPECT_TRUE(native_layout_has_inline_slots(NativeLayoutId::Exception));
    EXPECT_TRUE(native_layout_has_inline_slots(NativeLayoutId::StopIteration));
    EXPECT_FALSE(native_layout_has_inline_slots(NativeLayoutId::List));
    EXPECT_EQ(Object::native_static_reference_count(),
              InlineSlotObject::native_static_reference_count());
}

TEST(NativeLayoutDescriptor, NonSlotBuiltinClassesHaveZeroInlineCapacity)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    for(uint32_t idx = 1; idx < static_cast<uint32_t>(NativeLayoutId::Count);
        ++idx)
    {
        NativeLayoutId layout = static_cast<NativeLayoutId>(idx);
        ClassObject *cls = context.vm().class_for_native_layout(layout);
        if(cls == nullptr || native_layout_has_inline_slots(layout))
        {
            continue;
        }
        SCOPED_TRACE(idx);
        EXPECT_EQ(0u, cls->get_instance_inline_slot_capacity());
        EXPECT_EQ(0u,
                  cls->get_instance_root_shape()->get_inline_slot_capacity());
    }
}

TEST(NativeLayoutDescriptor, InlineCapacityRespectsPredefinedAndPhysicalBounds)
{
    EXPECT_FALSE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::Exception, 0));
    EXPECT_TRUE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::Exception, 1));
    EXPECT_FALSE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::Exception, 2));
    EXPECT_FALSE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::StopIteration, 1));
    EXPECT_TRUE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::StopIteration, 2));
    EXPECT_FALSE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::ClassObject, 4));
    EXPECT_TRUE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::ClassObject, 5));
    EXPECT_TRUE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::ClassObject, 48));
    EXPECT_FALSE(
        native_inline_slot_capacity_is_valid(NativeLayoutId::ClassObject, 49));
    EXPECT_TRUE(native_inline_slot_capacity_is_valid(NativeLayoutId::Instance,
                                                     INT32_MAX));
    EXPECT_FALSE(native_inline_slot_capacity_is_valid(NativeLayoutId::Instance,
                                                      uint32_t{INT32_MAX} + 1));
}

#ifndef NDEBUG
TEST(NativeLayoutDescriptor, CachedSliceAllocationRejectsInvalidInlineCapacity)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<ClassObject> cls =
        TValue<ClassObject>::from_oop(context.vm().slice_class());
    for(uint32_t capacity: {2u, 4u})
    {
        Shape *shape(Shape::make_root_with_descriptors(
            cls, nullptr, 0, 0, 0, capacity, immutable_shape_flags()));
        EXPECT_DEATH(
            context.thread()->make_object_raw_with_initial_shape<Slice>(
                shape, Value::None(), Value::None(), Value::None()),
            "native_inline_slot_capacity_is_valid");
    }
}

TEST(NativeLayoutDescriptor, ShapeInstallationRejectsFixedCapacityOverflow)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<Slice> slice(
        context.thread()->make_object_value_with_initial_shape<Slice>(
            context.vm().slice_class()->get_instance_root_shape(),
            Value::None(), Value::None(), Value::None()));
    Shape *shape(Shape::make_root_with_descriptors(
        TValue<ClassObject>::from_oop(context.vm().slice_class()), nullptr, 0,
        0, 0, 4, immutable_shape_flags()));
    EXPECT_DEATH(slice.extract()->set_shape(context.thread(), shape),
                 "native_inline_slot_capacity_is_valid");
}

TEST(NativeLayoutDescriptor, DynamicInstanceCapacityIsCheckedBeforeAllocation)
{
    EXPECT_DEATH(Instance::allocation_size_for(uint32_t{INT32_MAX} + 1),
                 "dynamic_inline_slot_count <= INT32_MAX");
}
#endif

TEST(NativeLayoutDescriptor, ModuleObjectReferenceCountCoversManagedFields)
{
    EXPECT_EQ(InlineSlotObject::native_static_reference_count() +
                  ModuleObject::module_inline_storage_slot_count + 2 +
                  WeakValidityCellArray::embedded_value_count,
              ModuleObject::native_static_reference_count());
    expect_static_native_layout_descriptor<ModuleObject>();
}

TEST(NativeLayout, ObjectAndValueConversionHelpersUseExactLayout)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *string = context.thread()->make_internal_raw<String>(L"layout");
    Value string_value = Value::from_oop(string);
    Object *object = string_value.get_ptr<Object>();

    EXPECT_EQ(NativeLayoutId::String, object->native_layout_id());
    EXPECT_TRUE(has_native_layout<String>(object));
    EXPECT_FALSE(has_native_layout<Dict>(object));
    EXPECT_EQ(string, try_native_cast<String>(object));
    EXPECT_EQ(nullptr, try_native_cast<Dict>(object));
    EXPECT_EQ(string, native_cast<String>(object));
    EXPECT_TRUE(has_native_layout<String>(string_value));
    EXPECT_EQ(string, try_native_cast<String>(string_value));
    EXPECT_EQ(string, native_cast<String>(string_value));
    EXPECT_EQ(nullptr, try_native_cast<String>(Value::None()));
}

TEST(NativeLayoutDescriptor,
     ListNativeReferenceSpanStartsAtInheritedObjectCells)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(List::native_layout).references;

    EXPECT_EQ(Object::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(List::native_static_reference_count(),
              references.static_reference_count);
}

TEST(NativeLayoutDescriptor, FixedObjectSubclassesUseNativeStaticDescriptors)
{
    expect_static_native_layout_descriptor<RangeIterator>();
    expect_static_native_layout_descriptor<TupleIterator>();
    expect_static_native_layout_descriptor<ListIterator>();
    expect_static_native_layout_descriptor<Cell>();
    expect_static_native_layout_descriptor<ExceptionObject>();
    expect_static_native_layout_descriptor<StopIterationObject>();
    expect_static_native_layout_descriptor<Function>();
    expect_static_native_layout_descriptor<Dict>();
    expect_static_native_layout_descriptor<SlotDict>();
    expect_static_native_layout_descriptor<ClassObject>();
}

TEST(NativeLayoutDescriptor, CellOwnsAndTracesItsCurrentValue)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation_scope(thread);
    TValue<List> first(thread->make_object_value<List>());
    TValue<List> second(thread->make_object_value<List>());

    TValue<Cell> cell(thread->make_object_value<Cell>(Value::not_present()));
    EXPECT_EQ(Value::not_present(), cell.extract()->value());

    cell.extract()->set_value(thread, first.raw_value());
    EXPECT_EQ(first.raw_value(), cell.extract()->value());

    cell.extract()->set_value(thread, second.raw_value());
    EXPECT_EQ(second.raw_value(), cell.extract()->value());

    size_t value_slots = 0;
    visit_strong_reference_slots(cell.extract(), [&](HeapReferenceSlot slot) {
        EXPECT_NE(first.extract(), slot.load_pointer());
        if(slot.load_pointer() == second.extract())
        {
            ++value_slots;
        }
    });
    EXPECT_EQ(1u, value_slots);

    cell.extract()->set_value(thread, Value::not_present());
    EXPECT_EQ(Value::not_present(), cell.extract()->value());
}

static TValue<CodeObject> make_one_freevar_code(test::VmTestContext &context)
{
    auto name =
        context.vm().get_or_create_interned_string_value(L"closure_fixture");
    Scope *scope(
        context.thread()->make_internal_raw<Scope>(context.thread(), nullptr));
    CodeObjectBuilder builder(&context.vm(), nullptr,
                              context.vm().global_builtins_module(), scope,
                              name);
    builder.configure_positional_function(1);
    scope->register_slot_index_for_write(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"captured"));
    builder.set_n_freevars(1);
    builder.emit_lda_none(0).value();
    builder.emit_return(0).value();
    return TValue<CodeObject>(
        TValue<CodeObject>::from_oop(builder.finalize().value()));
}

TEST(NativeLayoutDescriptor, FunctionMetadataSlotsAreWritable)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    TValue<String> original(thread->make_object_value<String>(L"original"));
    TValue<String> replacement(
        thread->make_object_value<String>(L"replacement"));
    auto *module = context.make_test_module_object(
        original, context.vm().global_builtins_module().raw_value());
    TValue<CodeObject> code(thread->make_object_value<CodeObject>(
        nullptr, TValue<ModuleObject>::from_oop(module), nullptr, original));
    code.extract()->lexical_qualname = Optional<TValue<String>>::some(original);
    {
        TValue<Function> fn(thread->make_object_value<Function>(
            code, Optional<TValue<String>>::none()));
        auto rewrite = [&](String *from, String *to) {
            visit_strong_reference_slots(fn.extract(),
                                         [&](HeapReferenceSlot slot) {
                                             if(slot.load_pointer() == from)
                                             {
                                                 slot.rewrite_pointer(to);
                                             }
                                         });
        };
        rewrite(original.extract(), replacement.extract());
        for(auto field: {L"__name__", L"__qualname__", L"__module__"})
        {
            EXPECT_EQ(
                replacement.raw_value(),
                fn.extract()->get_own_property(interned_string(thread, field)));
        }
        rewrite(replacement.extract(), original.extract());
    }
}

TEST(NativeLayoutDescriptor, FunctionsTraceTheirOwnClosureTuples)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation_scope(thread);
    auto code = make_one_freevar_code(context);
    ASSERT_EQ(1u, code.extract()->n_freevars);
    uint32_t first_local_slot =
        code.extract()->get_padded_n_parameters() + FrameHeaderSize;
    EXPECT_EQ(context.vm().get_or_create_interned_string_value(L"captured"),
              code.extract()->get_local_scope_ptr()->get_name_by_slot_index(
                  first_local_slot));

    auto make_function = [&](Value contents) {
        TValue<Cell> cell(thread->make_object_value<Cell>(contents));
        TValue<Tuple> tuple(thread->make_object_value<Tuple>(1));
        tuple.extract()->initialize_item_unchecked(thread, 0, cell.raw_value());
        return TValue<Function>(thread->make_object_value<Function>(
            code, Optional<TValue<String>>::none(),
            Optional<TValue<Tuple>>::none(),
            Optional<TValue<Tuple>>::some(tuple)));
    };
    auto first = make_function(Value::not_present());
    auto second = make_function(Value::from_smi(42));
    EXPECT_EQ(first.extract()->code_object.value(),
              second.extract()->code_object.value());
    ASSERT_TRUE(first.extract()->closure().has_value());
    ASSERT_TRUE(second.extract()->closure().has_value());
    Tuple *first_tuple = first.extract()->closure().value().extract();
    Tuple *second_tuple = second.extract()->closure().value().extract();
    EXPECT_NE(first_tuple, second_tuple);
    EXPECT_NE(first_tuple->item_unchecked(0), second_tuple->item_unchecked(0));

    size_t closure_slots = 0;
    visit_strong_reference_slots(first.extract(), [&](HeapReferenceSlot slot) {
        HeapObject *target = slot.load_pointer();
        EXPECT_NE(second_tuple, target);
        if(target == first_tuple)
        {
            ++closure_slots;
        }
    });
    EXPECT_EQ(1u, closure_slots);
}

TEST(NativeLayoutDescriptor, FunctionConstructionRejectsInvalidClosures)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation_scope(thread);
    auto code = make_one_freevar_code(context);
    TValue<CodeObject> closure_free_code(
        TValue<CodeObject>::from_oop(context.compile_file(L"pass\n")));
    auto no_docstring = Optional<TValue<String>>::none();
    auto no_defaults = Optional<TValue<Tuple>>::none();
    TValue<Function> closure_free(
        thread->make_object_value<Function>(closure_free_code, no_docstring));
    EXPECT_EQ(0u, closure_free_code.extract()->n_freevars);
    EXPECT_FALSE(closure_free.extract()->closure().has_value());

    TValue<Tuple> empty(thread->make_object_value<Tuple>(0));
    TValue<Tuple> non_cell(thread->make_object_value<Tuple>(1));
    non_cell.extract()->initialize_item_unchecked(thread, 0,
                                                  Value::from_smi(1));
    auto empty_closure = Optional<TValue<Tuple>>::some(empty);
    auto non_cell_closure = Optional<TValue<Tuple>>::some(non_cell);

    // Earlier tests may have made stderr wide-oriented. Re-execute so the
    // child can write fatal's byte-oriented diagnostic to fresh stderr.
    const auto previous_death_test_style = GTEST_FLAG_GET(death_test_style);
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH((void)thread->make_object_value<Function>(code, no_docstring),
                 "does not match the free-variable count");
    EXPECT_DEATH((void)thread->make_object_value<Function>(
                     code, no_docstring, no_defaults, empty_closure),
                 "does not match the free-variable count");
    EXPECT_DEATH(
        (void)thread->make_object_value<Function>(
            closure_free_code, no_docstring, no_defaults, empty_closure),
        "does not match the free-variable count");
    EXPECT_DEATH((void)thread->make_object_value<Function>(
                     code, no_docstring, no_defaults, non_cell_closure),
                 "contains a non-cell value");
    GTEST_FLAG_SET(death_test_style, previous_death_test_style);
}

TEST(NativeLayoutDescriptor, BigIntUsesInheritedObjectReferenceDescriptor)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(BigInt::native_layout).references;

    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(Object::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(Object::native_static_reference_count(),
              references.static_reference_count);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(BigInt::native_layout).object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, BigIntExactSizedAllocationMapsToIntClass)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    BigInt *bigint =
        make_uninitialized_bigint_for_digits(context.thread(), 3, -1);

    EXPECT_EQ(NativeLayoutId::BigInt, bigint->native_layout_id());
    EXPECT_EQ(context.vm().int_class(), bigint->get_shape()->get_class());
    EXPECT_EQ(3u, bigint->n_digits());
    EXPECT_EQ(-1, bigint->signum());
    EXPECT_EQ(3u, bigint->view().n_digits);
    EXPECT_EQ(-1, bigint->view().signum);
    EXPECT_EQ(3u, bigint->mutable_view_for_initialization().capacity);
    EXPECT_EQ(BigInt::allocation_size_for(3), object_size_in_bytes(bigint));
}

TEST(NativeLayoutDescriptor, BigIntZeroAllocationStillHasOneDigitSlot)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    BigInt *bigint =
        make_uninitialized_bigint_for_digits(context.thread(), 0, 0);

    EXPECT_EQ(0u, bigint->n_digits());
    EXPECT_EQ(0, bigint->signum());
    EXPECT_EQ(0u, bigint->view().n_digits);
    EXPECT_EQ(0, bigint->view().signum);
    EXPECT_EQ(1u, bigint->mutable_view_for_initialization().capacity);
    EXPECT_EQ(sizeof(BigInt), BigInt::allocation_size_for(0));
    EXPECT_EQ(BigInt::allocation_size_for(0), object_size_in_bytes(bigint));
}

TEST(NativeLayoutDescriptor, ValidityCellUsesEmptyStaticDescriptor)
{
    expect_static_native_layout_descriptor<ValidityCell>();
    EXPECT_EQ(0u, ValidityCell::native_static_reference_count());
}

TEST(NativeLayoutDescriptor, HandleChunkUsesStaticManagedCellSpan)
{
    expect_static_native_layout_descriptor<HandleChunk>();
    EXPECT_EQ(HandleChunk::CellCount,
              HandleChunk::native_static_reference_count());
}

TEST(NativeHandle, ArgumentHandleAliasesOriginalRootedSlot)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Value slot = Value::from_smi(1);
    clover_context handle_context{context.thread(), nullptr, nullptr};

    clover_handle handle = handle_from_rooted_slot(&handle_context, &slot);

    EXPECT_EQ(reinterpret_cast<uintptr_t>(&slot), handle);
    EXPECT_EQ(Value::from_smi(1), resolve_handle(handle));
    slot = Value::from_smi(2);
    EXPECT_EQ(Value::from_smi(2), resolve_handle(handle));
}

TEST(NativeHandle, HandlesUseFrameCellsThenOverflowStorage)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Value frame_cells[native_handle_detail::frame_handle_cell_count];
    for(Value &cell: frame_cells)
    {
        cell = Value::not_present();
    }
    clover_context handle_context{
        context.thread(), frame_cells,
        frame_cells + native_handle_detail::frame_handle_cell_count - 1};

    Float *frame_float =
        context.thread()->make_object_value<Float>(1.5).extract();
    clover_handle first =
        allocate_handle(&handle_context, Value::from_oop(frame_float));
    EXPECT_EQ(reinterpret_cast<uintptr_t>(frame_cells), first);

    for(size_t idx = 1; idx < native_handle_detail::frame_handle_cell_count - 1;
        ++idx)
    {
        (void)allocate_handle(&handle_context, Value::from_smi(int64_t(idx)));
    }
    ASSERT_TRUE(frame_cells[native_handle_detail::frame_handle_cell_count - 1]
                    .is_collectible_ptr());
    ASSERT_EQ(NativeLayoutId::HandleChunk,
              frame_cells[native_handle_detail::frame_handle_cell_count - 1]
                  .as.ptr->native_layout_id());

    Float *overflow_float =
        context.thread()->make_object_value<Float>(2.5).extract();
    clover_handle overflow_handle =
        allocate_handle(&handle_context, Value::from_oop(overflow_float));
    auto *chunk = static_cast<HandleChunk *>(
        frame_cells[native_handle_detail::frame_handle_cell_count - 1].as.ptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(chunk->slots), overflow_handle);
    EXPECT_EQ(Value::from_oop(frame_float), resolve_handle(first));
    EXPECT_EQ(Value::from_oop(overflow_float), resolve_handle(overflow_handle));
}

TEST(NativeHandle, ExistingOverflowChunkIsRememberedOnceAfterCollection)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope active(thread);
    test::NativeHandleRootRegion region(thread);
    auto handles = region.make_context();
    for(size_t i = 0; i < native_handle_detail::frame_handle_cell_count - 1;
        ++i)
        (void)allocate_handle(&handles, Value::None());
    auto *chunk = handles.current_chunk;
    ASSERT_NE(chunk, nullptr);
    ASSERT_EQ(chunk->generation_state(), HeapGenerationState::OldRemembered);
    ASSERT_TRUE(context.collect_at_safepoint());
    ASSERT_EQ(chunk->generation_state(), HeapGenerationState::Old);
    auto first = allocate_handle(
        &handles, Value::from_oop(thread->make_object_raw<Float>(1.5)));
    auto second = allocate_handle(
        &handles, Value::from_oop(thread->make_object_raw<Float>(2.5)));
    EXPECT_EQ(chunk->generation_state(), HeapGenerationState::OldRemembered);
    int count = 0;
    thread->remembered_set().for_each_owner(
        [&](HeapObject *owner) { count += owner == chunk; });
    EXPECT_EQ(count, 1);
    ASSERT_TRUE(context.collect_at_safepoint());
    EXPECT_EQ(chunk->generation_state(), HeapGenerationState::Old);
    EXPECT_EQ(resolve_handle(first).get_ptr<Float>()->value(), 1.5);
    EXPECT_EQ(resolve_handle(second).get_ptr<Float>()->value(), 2.5);
}

TEST(NativeHandle, PublishedFrameAndOverflowHandlesSurviveReclamation)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation_scope(thread);
    {
        test::NativeHandleRootRegion root_region(thread);
        clover_context handle_context = root_region.make_context();

        auto frame_code = test::make_stable_test_code(*thread);
        clover_handle frame_handle =
            allocate_handle(&handle_context, frame_code.raw_value());

        for(size_t idx = 1;
            idx < native_handle_detail::frame_handle_cell_count - 1; ++idx)
        {
            (void)allocate_handle(&handle_context,
                                  Value::from_smi(int64_t(idx)));
        }
        Value chunk_value =
            *(thread->clover_frame_frontier() +
              native_handle_detail::frame_handle_cell_count - 1);
        ASSERT_TRUE(chunk_value.is_collectible_ptr());

        auto overflow_code = test::make_stable_test_code(*thread);
        clover_handle overflow_handle =
            allocate_handle(&handle_context, overflow_code.raw_value());

        ASSERT_TRUE(context.collect_at_safepoint());

        EXPECT_EQ(frame_code.raw_value(), resolve_handle(frame_handle));
        EXPECT_EQ(overflow_code.raw_value(), resolve_handle(overflow_handle));
        EXPECT_TRUE(
            has_native_layout<CodeObject>(resolve_handle(frame_handle)));
        EXPECT_TRUE(
            has_native_layout<CodeObject>(resolve_handle(overflow_handle)));
    }
}

TEST(NativeLayoutDescriptor, ScopeUsesNativeStaticReferenceDescriptor)
{
    expect_static_native_layout_descriptor<Scope>();
}

TEST(NativeLayoutDescriptor, ScopeNativeReferenceSpanStartsAtParentScope)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(Scope::native_layout).references;

    EXPECT_EQ(Scope::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(Scope::native_static_reference_count(),
              references.static_reference_count);
}

TEST(NativeLayoutDescriptor, StringUsesStaticReferencesAndCustomObjectSize)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(String::native_layout).references;

    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(String::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(Object::native_static_reference_count() + 2,
              references.static_reference_count);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(String::native_layout).object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, StaticObjectSizeQueryUsesDescriptorConstant)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    List *list = context.thread()->make_object_raw<List>();

    EXPECT_EQ(sizeof(List), object_size_in_bytes(list));
}

TEST(NativeLayoutDescriptor, NewObjectSizeReportsCurrentLayoutExtent)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    size_t expected_list_size = sizeof(List);
    List *list = context.thread()->make_object_raw<List>();
    EXPECT_EQ(expected_list_size, object_size_in_bytes(list));

    size_t expected_range_iterator_size = sizeof(RangeIterator);
    RangeIterator *range_iterator =
        context.thread()->make_object_raw<RangeIterator>(
            TValue<SMI>::from_smi(0), TValue<SMI>::from_smi(3),
            TValue<SMI>::from_smi(1));
    EXPECT_EQ(expected_range_iterator_size,
              object_size_in_bytes(range_iterator));

    size_t expected_string_size = String::allocation_size_for(5);
    String *str = context.thread()->make_object_raw<String>(L"hello");
    EXPECT_EQ(expected_string_size, object_size_in_bytes(str));

    size_t expected_tuple_size = Tuple::allocation_size_for(5);
    Tuple *tuple = context.thread()->make_object_raw<Tuple>(5);
    EXPECT_EQ(expected_tuple_size, object_size_in_bytes(tuple));

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"SizedInstance"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 4, context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);
    EXPECT_EQ(Instance::allocation_size_for(uint32_t{4}),
              object_size_in_bytes(instance));
}

TEST(NativeLayoutDescriptor, StringCustomObjectSizeUsesStoredCount)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    String *str = context.thread()->make_object_raw<String>(L"hello");

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(String::native_layout).object_size;

    ASSERT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
    EXPECT_EQ(String::allocation_size_for(5),
              object_size.custom_size_in_bytes(str));
    EXPECT_EQ(String::allocation_size_for(5), object_size_in_bytes(str));
}

TEST(NativeLayoutDescriptor,
     StringNativeReferenceSpanStartsAtInheritedObjectCells)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(String::native_layout).references;

    EXPECT_EQ(Object::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(String::native_static_reference_count(),
              references.static_reference_count);
}

TEST(NativeLayoutDescriptor, TupleUsesDynamicSmiReferencesAndCustomObjectSize)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(Tuple::native_layout).references;

    EXPECT_EQ(ReferenceKind::DynamicSmiSpan, references.kind);
    EXPECT_EQ(Tuple::native_value_count_offset_in_words(),
              references.count_offset_words);
    EXPECT_EQ(Tuple::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(Tuple::native_additional_reference_count(),
              references.additional_reference_count);
    EXPECT_EQ(Object::native_static_reference_count() + 1,
              references.additional_reference_count);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(Tuple::native_layout).object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, CompactTupleDynamicSmiReferenceSpanUsesStoredCount)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Tuple *tuple = context.thread()->make_object_raw<Tuple>(3);
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(Tuple::native_layout).references;

    Value count_value =
        *(reinterpret_cast<Value *>(tuple) + references.count_offset_words);
    ASSERT_TRUE(count_value.is_smi());
    EXPECT_EQ(3, count_value.get_smi());
    EXPECT_EQ(Object::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(Tuple::native_additional_reference_count(),
              references.additional_reference_count);

    auto span = resolve_ordinary_reference_span(tuple, references);
    ASSERT_TRUE(span.has_value());
    EXPECT_EQ(Object::native_value_offset_in_words(), span->value_offset_words);
    EXPECT_EQ(3u + Object::native_static_reference_count() + 1,
              span->value_count);
}

TEST(NativeLayoutDescriptor, TupleCustomObjectSizeUsesStoredCount)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Tuple *tuple = context.thread()->make_object_raw<Tuple>(5);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(Tuple::native_layout).object_size;

    ASSERT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
    EXPECT_EQ(Tuple::allocation_size_for(5),
              object_size.custom_size_in_bytes(tuple));
    EXPECT_EQ(Tuple::allocation_size_for(5), object_size_in_bytes(tuple));
}

TEST(NativeLayoutDescriptor,
     InstanceUsesDynamicPropertyCountReferencesAndCustomObjectSize)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(Instance::native_layout).references;

    EXPECT_EQ(ReferenceKind::DynamicPropertyCountSpan, references.kind);
    EXPECT_EQ(Instance::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(Instance::native_additional_reference_count(),
              references.additional_reference_count);
    EXPECT_EQ(InlineSlotObject::native_static_reference_count(),
              references.additional_reference_count);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(Instance::native_layout).object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, InstanceInitializedPrefixExceedsUint16)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto name = context.vm().get_or_create_interned_string_value(L"WideInline");
    auto *cls = thread->make_internal_raw<ClassObject>(
        thread, name, 65537, context.vm().object_class(),
        NativeLayoutId::Instance);
    auto *instance = thread->make_internal_raw<Instance>(cls);
    instance->write_empty_storage_location(thread, {65535, StorageKind::Inline},
                                           Value::from_smi(42));
    ASSERT_EQ(65536u, instance->property_slot_count());
    EXPECT_TRUE(instance->inline_slot_base()[65534].is_not_present());
    EXPECT_EQ(Value::from_smi(42), instance->inline_slot_base()[65535]);
    auto info = native_layout_info(instance);
    ASSERT_TRUE(info.strong_span.has_value());
    EXPECT_EQ(InlineSlotObject::native_static_reference_count() + 65536,
              info.strong_span->value_count);
    EXPECT_EQ(sizeof(Instance) + 65536 * sizeof(Value), info.copy_size);
    EXPECT_EQ(info.copy_size + sizeof(Value), info.allocated_size);
}

TEST(NativeLayoutDescriptor,
     InstancePropertySlotCountTracksInitializedInlineSlots)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<String> small_name(
        context.vm().get_or_create_interned_string_value(L"Small"));
    TValue<String> large_name(
        context.vm().get_or_create_interned_string_value(L"Large"));
    ClassObject *small_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), small_name, 1, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *large_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), large_name, 7, context.vm().object_class(),
        NativeLayoutId::Instance);

    Instance *small = context.thread()->make_internal_raw<Instance>(small_cls);
    Instance *large = context.thread()->make_internal_raw<Instance>(large_cls);

    EXPECT_EQ(0u, small->property_slot_count());
    EXPECT_EQ(0u, large->property_slot_count());

    const ReferenceDescriptor &references =
        native_layout_descriptor_for(Instance::native_layout).references;

    EXPECT_EQ(Object::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(Instance::native_additional_reference_count(),
              references.additional_reference_count);

    for(Instance *instance: {small, large})
    {
        auto span = resolve_ordinary_reference_span(instance, references);
        ASSERT_TRUE(span.has_value());
        EXPECT_EQ(Object::native_value_offset_in_words(),
                  span->value_offset_words);
        EXPECT_EQ(InlineSlotObject::native_static_reference_count(),
                  span->value_count);
        NativeLayoutInfo info = native_layout_info(instance);
        EXPECT_EQ(object_size_in_bytes(instance), info.allocated_size);
        EXPECT_EQ(sizeof(Instance), info.copy_size);
        ASSERT_TRUE(info.strong_span.has_value());
        EXPECT_EQ(span->value_offset_words,
                  info.strong_span->value_offset_words);
        EXPECT_EQ(span->value_count, info.strong_span->value_count);
    }

    ASSERT_TRUE(
        large
            ->set_own_property(context.thread(), small_name, Value::from_smi(1))
            .value());
    auto span = resolve_ordinary_reference_span(large, references);
    ASSERT_TRUE(span.has_value());
    // Seven cells are reserved, but only the initialized cell joins the span.
    EXPECT_EQ(InlineSlotObject::native_static_reference_count() + 1,
              span->value_count);
    NativeLayoutInfo info = native_layout_info(large);
    EXPECT_EQ(Instance::allocation_size_for(uint32_t{7}), info.allocated_size);
    EXPECT_EQ(sizeof(Instance) + sizeof(Value), info.copy_size);
    ASSERT_TRUE(info.strong_span.has_value());
    EXPECT_EQ(span->value_count, info.strong_span->value_count);
}

TEST(NativeLayoutDescriptor, InstanceCustomObjectSizeUsesShapeCapacity)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"SizedInstance"));
    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(Instance::native_layout).object_size;

    ASSERT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
    for(uint32_t capacity: {0u, 1u, 4u})
    {
        ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
            context.thread(), cls_name, capacity, context.vm().object_class(),
            NativeLayoutId::Instance);
        Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

        EXPECT_EQ(0u, instance->property_slot_count());
        EXPECT_EQ(Instance::allocation_size_for(capacity),
                  object_size.custom_size_in_bytes(instance));
        EXPECT_EQ(Instance::allocation_size_for(capacity),
                  object_size_in_bytes(instance));
    }
}

TEST(NativeLayoutDescriptor, InstanceSizeStaysFixedAsInitializedSlotsChange)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Transitioned"));
    TValue<String> a_name(
        context.vm().get_or_create_interned_string_value(L"a"));
    TValue<String> b_name(
        context.vm().get_or_create_interned_string_value(L"b"));
    TValue<String> c_name(
        context.vm().get_or_create_interned_string_value(L"c"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 1, context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

    size_t allocated_size = Instance::allocation_size_for(uint32_t{1});
    ASSERT_EQ(0u, instance->property_slot_count());
    EXPECT_EQ(allocated_size, object_size_in_bytes(instance));
    ASSERT_TRUE(
        instance->set_own_property(context.thread(), a_name, Value::from_smi(1))
            .value());
    EXPECT_EQ(1u, instance->property_slot_count());
    EXPECT_EQ(allocated_size, object_size_in_bytes(instance));
    ASSERT_TRUE(
        instance->set_own_property(context.thread(), b_name, Value::from_smi(2))
            .value());
    ASSERT_TRUE(
        instance->set_own_property(context.thread(), c_name, Value::from_smi(3))
            .value());

    EXPECT_EQ(Value::from_smi(1), instance->get_own_property(a_name));
    EXPECT_EQ(Value::from_smi(2), instance->get_own_property(b_name));
    EXPECT_EQ(Value::from_smi(3), instance->get_own_property(c_name));
    EXPECT_EQ(1u, instance->property_slot_count());
    EXPECT_EQ(allocated_size, object_size_in_bytes(instance));

    ASSERT_TRUE(instance->delete_own_property(context.thread(), a_name));
    ASSERT_TRUE(instance->delete_own_property(context.thread(), b_name));
    EXPECT_TRUE(instance->inline_slot_base()[0].is_not_present());
    EXPECT_TRUE(instance->get_own_property(a_name).is_not_present());
    EXPECT_TRUE(instance->get_own_property(b_name).is_not_present());
    EXPECT_EQ(1u, instance->property_slot_count());
    EXPECT_EQ(allocated_size, object_size_in_bytes(instance));
    NativeLayoutInfo info = native_layout_info(instance);
    EXPECT_EQ(allocated_size, info.allocated_size);
    // Deleted inline slots remain initialized; overflow properties do not
    // extend the inline copy prefix.
    EXPECT_EQ(sizeof(Instance) + sizeof(Value), info.copy_size);
    ASSERT_TRUE(info.strong_span.has_value());
    EXPECT_EQ(InlineSlotObject::native_static_reference_count() + 1,
              info.strong_span->value_count);
}

TEST(NativeLayoutDescriptor,
     InstanceOverflowPropertiesDoNotInitializeInlineSlots)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"OverflowOnly"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"attr"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 0, context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

    ASSERT_TRUE(
        instance
            ->set_own_property(context.thread(), attr_name, Value::from_smi(1))
            .value());

    EXPECT_EQ(Value::from_smi(1), instance->get_own_property(attr_name));
    EXPECT_EQ(0u, instance->property_slot_count());
    NativeLayoutInfo info = native_layout_info(instance);
    EXPECT_EQ(sizeof(Instance), info.allocated_size);
    EXPECT_EQ(sizeof(Instance), info.copy_size);
    ASSERT_TRUE(info.strong_span.has_value());
    EXPECT_EQ(InlineSlotObject::native_static_reference_count(),
              info.strong_span->value_count);
}

TEST(NativeLayoutDescriptor, CodeObjectUsesCustomReferenceDescriptor)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(CodeObject::native_layout).references;

    EXPECT_EQ(ReferenceKind::Custom, references.kind);
    EXPECT_EQ(CodeObject::destroy,
              native_layout_descriptor_for(CodeObject::native_layout).destroy);
    EXPECT_TRUE(references.has_custom_strong_slots);
    EXPECT_EQ(nullptr, references.visit_weak_units);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(CodeObject::native_layout).object_size;

    EXPECT_EQ(ObjectSizeKind::StaticSize, object_size.kind);
    EXPECT_EQ(sizeof(CodeObject), object_size.static_size_in_bytes);
}

TEST(NativeLayoutDescriptor, ShapeUsesCustomScanningAndCustomObjectSize)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(Shape::native_layout).references;

    EXPECT_EQ(ReferenceKind::Custom, references.kind);
    EXPECT_EQ(Shape::destroy,
              native_layout_descriptor_for(Shape::native_layout).destroy);
    EXPECT_TRUE(references.has_custom_strong_slots);
    EXPECT_EQ(nullptr, references.visit_weak_units);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(Shape::native_layout).object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, ShapeNativeObjectSizeUsesPropertyCount)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    ClassObject *cls = context.vm().object_class();
    Shape *shape = context.thread()->make_internal_raw<Shape>(
        TValue<ClassObject>::from_oop(cls), 0, 3, 0,
        shape_flag(ShapeFlag::None), 0);

    EXPECT_EQ(Shape::allocation_size_for(3), object_size_in_bytes(shape));
}

TEST(NativeLayoutDescriptor,
     OverflowSlotsUsesDynamicPropertyCountReferenceDescriptor)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(OverflowSlots::native_layout).references;

    EXPECT_EQ(ReferenceKind::DynamicPropertyCountSpan, references.kind);
    EXPECT_EQ(OverflowSlots::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(0u, references.additional_reference_count);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(OverflowSlots::native_layout).object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, OverflowSlotsNativeReferenceSpanUsesCapacity)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    OverflowSlots *overflow_slots =
        context.thread()->make_internal_raw<OverflowSlots>(2, 5);
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(OverflowSlots::native_layout).references;

    EXPECT_EQ(OverflowSlots::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(0u, references.additional_reference_count);
    EXPECT_EQ(5u, overflow_slots->property_slot_count());

    auto span = resolve_ordinary_reference_span(overflow_slots, references);
    ASSERT_TRUE(span.has_value());
    EXPECT_EQ(OverflowSlots::native_value_offset_in_words(),
              span->value_offset_words);
    EXPECT_EQ(5u, span->value_count);
}

TEST(NativeLayoutDescriptor, OverflowSlotsNativeObjectSizeUsesCapacity)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    OverflowSlots *overflow_slots =
        context.thread()->make_internal_raw<OverflowSlots>(2, 5);

    EXPECT_EQ(OverflowSlots::allocation_size_for(5),
              object_size_in_bytes(overflow_slots));
}

TEST(NativeLayoutDescriptor, RawArrayBackingUsesEmptyReferenceDescriptor)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(RawArrayBacking::native_layout).references;

    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(0u, references.static_reference_count);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(RawArrayBacking::native_layout)
            .object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, RawArrayBackingNativeObjectSizeUsesStorageBytes)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    RawArrayBacking *backing =
        context.thread()->make_internal_raw<RawArrayBacking>(27);

    EXPECT_EQ(RawArrayBacking::allocation_size_for(27),
              object_size_in_bytes(backing));
}

TEST(NativeLayoutDescriptor, ScaledSpanCountsRecordsBeforeAddingFixedCells)
{
    ValueArrayBacking backing(2);
    auto descriptor = ReferenceDescriptor::dynamic_smi_span(
        ValueArrayBacking::native_value_count_offset_in_words(),
        ValueArrayBacking::native_value_offset_in_words(), 1, 3);
    auto span = resolve_ordinary_reference_span(&backing, descriptor);
    ASSERT_TRUE(span.has_value());
    EXPECT_EQ(7u, span->value_count);
    descriptor.count_multiplier = 0;
    EXPECT_FALSE(native_layout_descriptor_detail::reference_descriptor_is_valid(
        descriptor));
}

TEST(NativeLayoutDescriptor, ValueArrayBackingUsesDynamicSmiReferenceDescriptor)
{
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(ValueArrayBacking::native_layout)
            .references;

    EXPECT_EQ(ReferenceKind::DynamicSmiSpan, references.kind);
    EXPECT_EQ(ValueArrayBacking::native_value_count_offset_in_words(),
              references.count_offset_words);
    EXPECT_EQ(ValueArrayBacking::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(0u, references.additional_reference_count);

    const ObjectSizeDescriptor &object_size =
        native_layout_descriptor_for(ValueArrayBacking::native_layout)
            .object_size;

    EXPECT_EQ(ObjectSizeKind::Custom, object_size.kind);
    ASSERT_NE(nullptr, object_size.custom_size_in_bytes);
}

TEST(NativeLayoutDescriptor, ValueArrayBackingNativeReferenceSpanUsesCellCount)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    ValueArrayBacking *backing =
        context.thread()->make_internal_raw<ValueArrayBacking>(7);
    const ReferenceDescriptor &references =
        native_layout_descriptor_for(ValueArrayBacking::native_layout)
            .references;

    EXPECT_EQ(7u, backing->value_cell_count());
    EXPECT_EQ(ValueArrayBacking::native_value_offset_in_words(),
              references.value_offset_words);
    EXPECT_EQ(ValueArrayBacking::allocation_size_for(7),
              object_size_in_bytes(backing));
}

TEST(NativeLayoutDescriptor, ValueArrayBackingStoresLargeCellCount)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    size_t cell_count =
        static_cast<size_t>(std::numeric_limits<uint16_t>::max()) + 1;
    ValueArrayBacking *backing =
        context.thread()->make_internal_raw<ValueArrayBacking>(cell_count);

    EXPECT_EQ(cell_count, backing->value_cell_count());
    EXPECT_EQ(0u, backing->property_slot_count());
    EXPECT_EQ(ValueArrayBacking::allocation_size_for(cell_count),
              object_size_in_bytes(backing));
}

TEST(NativeLayoutDescriptor, ValueArrayRejectsBackingCellCountOutsideSmiRange)
{
    // The cell count must overflow before allocation or publication.
    struct Owner : HeapObject
    {
        Owner() : HeapObject(NativeLayoutId::TestOnly) {}
        ValueArray<TwoValueCells> array;
    } owner;

    EXPECT_DEATH(
        {
            owner.array.reserve(nullptr, &owner,
                                static_cast<size_t>(value_smi_max) / 2 + 1);
        },
        "VM value array backing cell count exceeds SMI range");
}

TEST(NativeLayoutDescriptor, ValueArrayBackingRejectsCellCountOutsideSmiRange)
{
    EXPECT_DEATH(
        {
            ValueArrayBacking backing(static_cast<size_t>(value_smi_max) + 1);
            (void)backing;
        },
        "VM array backing count exceeds SMI range");
}

TEST(NativeLayoutDescriptor, WeakValidityCellArrayHasOnlyWeakElements)
{
    const auto &references = native_layout_descriptor_for(
                                 WeakValidityCellArrayBacking::native_layout)
                                 .references;
    EXPECT_EQ(ReferenceKind::StaticSpan, references.kind);
    EXPECT_EQ(0u, references.static_reference_count);
    EXPECT_NE(nullptr, references.visit_weak_units);
}

TEST(NativeLayoutDescriptor, WeakValidityCellArrayBackingStoresLargeCellCount)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    size_t cell_count =
        static_cast<size_t>(std::numeric_limits<uint16_t>::max()) + 1;
    WeakValidityCellArrayBacking *backing =
        context.thread()->make_internal_raw<WeakValidityCellArrayBacking>(
            cell_count);

    EXPECT_EQ(cell_count, backing->capacity());
    EXPECT_EQ(0u, backing->size());
    EXPECT_EQ(WeakValidityCellArrayBacking::allocation_size_for(cell_count),
              object_size_in_bytes(backing));
}

TEST(NativeLayoutDescriptor,
     WeakValidityCellArrayBackingRejectsCellCountOutsideSmiRange)
{
    EXPECT_DEATH(
        {
            WeakValidityCellArrayBacking backing(
                static_cast<size_t>(value_smi_max) + 1);
            (void)backing;
        },
        "VM array backing count exceeds SMI range");
}

TEST(NativeLayoutDescriptor, TestOnlyDescriptorsAreInvalid)
{
    size_t test_only_index =
        native_layout_descriptor_detail::native_layout_index(
            NativeLayoutId::TestOnly);
    const auto &descriptors =
        native_layout_descriptor_detail::native_layout_descriptors;
    const NativeLayoutDescriptor &descriptor = descriptors[test_only_index];
    const ReferenceDescriptor &references = descriptor.references;
    const ObjectSizeDescriptor &object_size = descriptor.object_size;

    EXPECT_FALSE(native_layout_descriptor_detail::reference_descriptor_is_valid(
        references));
    EXPECT_FALSE(
        native_layout_descriptor_detail::object_size_descriptor_is_valid(
            object_size));
    EXPECT_FALSE(
        native_layout_descriptor_detail::native_layout_descriptor_is_valid(
            descriptor));
}
