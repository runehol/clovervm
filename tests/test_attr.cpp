#include "builtin_types/dict.h"
#include "builtin_types/list.h"
#include "builtin_types/range_iterator.h"
#include "import_system/module_global.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/instance.h"
#include "object_model/property_storage.h"
#include "object_model/shape.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"
#include <gtest/gtest.h>

using namespace cl;

TEST(Attr, LoadAttrReturnsInstanceOwnPropertyBeforeClassMember)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    cls->set_own_property(context.thread(), attr_name, Value::from_smi(1))
        .value();

    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);
    instance->set_own_property(context.thread(), attr_name, Value::from_smi(2))
        .value();

    EXPECT_EQ(
        Value::from_smi(2),
        load_attr(context.thread(), Value::from_oop(instance), attr_name));
}

TEST(Attr, DescriptorProtocolExpiresWhenInheritedCellIsReplaced)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto *base = thread->make_internal_raw<ClassObject>(
        thread,
        TValue<String>(
            context.vm().get_or_create_interned_string_value(L"Base")),
        2, context.vm().object_class(), NativeLayoutId::Instance);
    auto *derived = thread->make_internal_raw<ClassObject>(
        thread,
        TValue<String>(
            context.vm().get_or_create_interned_string_value(L"Derived")),
        2, base, NativeLayoutId::Instance);
    ASSERT_TRUE(base->set_own_property(thread,
                                       thread->dunder_name(DunderName::Get),
                                       Value::from_smi(1))
                    .value());
    auto protocol = derived->get_or_create_descriptor_protocol(thread);
    ASSERT_TRUE(protocol.is_non_data_descriptor());
    ValidityCell *cell =
        derived->current_mro_shape_and_contents_validity_cell();
    ASSERT_NE(nullptr, cell);

    ASSERT_TRUE(base->set_own_property(thread,
                                       thread->dunder_name(DunderName::Set),
                                       Value::from_smi(2))
                    .value());
    EXPECT_EQ(cell, derived->current_mro_shape_and_contents_validity_cell());
    ASSERT_FALSE(cell->is_valid());

    // An unrelated lookup replaces the cell before descriptor classification.
    ValidityCell *replacement =
        derived->get_or_create_mro_shape_and_contents_validity_cell(thread);
    ASSERT_TRUE(replacement->is_valid());
    protocol = derived->get_or_create_descriptor_protocol(thread);
    EXPECT_TRUE(protocol.is_data_descriptor());
    EXPECT_TRUE(protocol.has_get());
    EXPECT_EQ(replacement,
              derived->current_mro_shape_and_contents_validity_cell());
}

TEST(Attr, BuiltinDescriptorProtocolReusesMroCellForNegativeResult)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto *type = context.vm().int_class();
    EXPECT_FALSE(
        type->get_or_create_descriptor_protocol(thread).is_descriptor());
    ValidityCell *cell = type->current_mro_shape_and_contents_validity_cell();
    ASSERT_NE(nullptr, cell);
    EXPECT_FALSE(
        type->get_or_create_descriptor_protocol(thread).is_descriptor());
    EXPECT_EQ(cell, type->current_mro_shape_and_contents_validity_cell());
}

TEST(Attr, DataDescriptorReadDescriptorTakesPrecedenceOverInstanceOwnProperty)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> descriptor_cls_name(
        context.vm().get_or_create_interned_string_value(L"Descriptor"));
    TValue<String> owner_cls_name(
        context.vm().get_or_create_interned_string_value(L"Owner"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));
    TValue<String> get_name(
        context.vm().get_or_create_interned_string_value(L"__get__"));
    TValue<String> set_name(
        context.vm().get_or_create_interned_string_value(L"__set__"));

    ClassObject *descriptor_cls =
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), descriptor_cls_name, 2,
            context.vm().object_class(), NativeLayoutId::Instance);
    descriptor_cls
        ->set_own_property(context.thread(), get_name, Value::from_smi(1))
        .value();
    descriptor_cls
        ->set_own_property(context.thread(), set_name, Value::from_smi(2))
        .value();

    Instance *descriptor =
        context.thread()->make_internal_raw<Instance>(descriptor_cls);
    ClassObject *owner_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), owner_cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    owner_cls
        ->set_own_property(context.thread(), attr_name,
                           Value::from_oop(descriptor))
        .value();

    Instance *instance =
        context.thread()->make_internal_raw<Instance>(owner_cls);
    instance->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();

    AttributeReadDescriptor read_descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);
    ASSERT_TRUE(read_descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::DataDescriptorGet,
              read_descriptor.plan.kind);
    EXPECT_EQ(Value::from_oop(descriptor), read_descriptor.lookup_value);
    EXPECT_TRUE(read_descriptor.plan.constant_or_getter.is_not_present());
    EXPECT_FALSE(read_descriptor.is_cacheable());
}

TEST(Attr, NonDataDescriptorReadDescriptorRunsAfterInstanceOwnProperty)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    StackHeapRoot<CodeObject> getter_code(
        context.thread(),
        context.compile_file(L"def __get__(self, obj, owner):\n"
                             L"    return 42\n"));
    ASSERT_FALSE(context.thread()
                     ->run_clovervm_code_object(getter_code.get())
                     .is_exception_marker());

    TValue<String> descriptor_cls_name(
        context.vm().get_or_create_interned_string_value(L"Descriptor"));
    TValue<String> owner_cls_name(
        context.vm().get_or_create_interned_string_value(L"Owner"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));
    TValue<String> get_name(
        context.vm().get_or_create_interned_string_value(L"__get__"));

    Value getter = load_module_global(
        context.thread(), getter_code->get_defining_module().extract(),
        get_name);
    ASSERT_TRUE(has_native_layout<Function>(getter));

    ClassObject *descriptor_cls =
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), descriptor_cls_name, 2,
            context.vm().object_class(), NativeLayoutId::Instance);
    descriptor_cls->set_own_property(context.thread(), get_name, getter)
        .value();

    Instance *descriptor =
        context.thread()->make_internal_raw<Instance>(descriptor_cls);
    ClassObject *owner_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), owner_cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    owner_cls
        ->set_own_property(context.thread(), attr_name,
                           Value::from_oop(descriptor))
        .value();

    Instance *instance =
        context.thread()->make_internal_raw<Instance>(owner_cls);
    instance->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();

    AttributeReadDescriptor read_descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);
    ASSERT_TRUE(read_descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, read_descriptor.plan.kind);
    EXPECT_EQ(nullptr, read_descriptor.plan.storage_owner);
    EXPECT_TRUE(read_descriptor.plan.constant_or_getter.is_not_present());
    EXPECT_EQ(Value::from_smi(7), load_attr_from_plan(Value::from_oop(instance),
                                                      read_descriptor.plan));

    EXPECT_TRUE(instance->delete_own_property(context.thread(), attr_name));
    read_descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);
    ASSERT_TRUE(read_descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::NonDataDescriptorGet,
              read_descriptor.plan.kind);
    EXPECT_EQ(Value::from_oop(descriptor), read_descriptor.lookup_value);
    EXPECT_EQ(getter, read_descriptor.plan.constant_or_getter);
    EXPECT_FALSE(read_descriptor.is_cacheable());
}

TEST(Attr, InstanceOwnReadDescriptorKeepsClassCacheBlockers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> descriptor_cls_name(
        context.vm().get_or_create_interned_string_value(L"Descriptor"));
    TValue<String> owner_cls_name(
        context.vm().get_or_create_interned_string_value(L"Owner"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));

    ClassObject *descriptor_cls =
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), descriptor_cls_name, 2,
            context.vm().object_class(), NativeLayoutId::Instance);
    Instance *descriptor =
        context.thread()->make_internal_raw<Instance>(descriptor_cls);
    ClassObject *owner_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), owner_cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    owner_cls
        ->set_own_property(context.thread(), attr_name,
                           Value::from_oop(descriptor))
        .value();

    Instance *instance =
        context.thread()->make_internal_raw<Instance>(owner_cls);
    instance->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();

    AttributeReadDescriptor read_descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(read_descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, read_descriptor.plan.kind);
    EXPECT_EQ(
        attribute_cache_blocker(AttributeCacheBlocker::MutableDescriptorType),
        read_descriptor.cache_blockers);
    EXPECT_EQ(nullptr, read_descriptor.lookup_validity_cell);
    EXPECT_FALSE(read_descriptor.is_cacheable());
    EXPECT_EQ(nullptr,
              owner_cls->current_mro_shape_and_contents_validity_cell());
}

TEST(Attr, InstanceClassReadDescriptorBlocksOnWinningMutableValue)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> descriptor_cls_name(
        context.vm().get_or_create_interned_string_value(L"Descriptor"));
    TValue<String> owner_cls_name(
        context.vm().get_or_create_interned_string_value(L"Owner"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));

    ClassObject *descriptor_cls =
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), descriptor_cls_name, 2,
            context.vm().object_class(), NativeLayoutId::Instance);
    Instance *descriptor =
        context.thread()->make_internal_raw<Instance>(descriptor_cls);
    ClassObject *owner_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), owner_cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    owner_cls
        ->set_own_property(context.thread(), attr_name,
                           Value::from_oop(descriptor))
        .value();

    Instance *instance =
        context.thread()->make_internal_raw<Instance>(owner_cls);

    AttributeReadDescriptor read_descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(read_descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, read_descriptor.plan.kind);
    EXPECT_EQ(
        attribute_cache_blocker(AttributeCacheBlocker::MutableDescriptorType),
        read_descriptor.cache_blockers);
    EXPECT_FALSE(read_descriptor.is_cacheable());
    EXPECT_EQ(nullptr, read_descriptor.lookup_validity_cell);
    EXPECT_EQ(nullptr,
              owner_cls->current_mro_shape_and_contents_validity_cell());
}

TEST(Attr, InstanceClassReadDescriptorInvalidatesOnClassContentsWrite)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, descriptor.plan.kind);
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_EQ(cell, cls->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(
        nullptr,
        cls->current_mro_and_metaclass_mro_shape_and_contents_validity_cell());
    ASSERT_EQ(Value::from_smi(7),
              load_attr_from_plan(Value::from_oop(instance), descriptor.plan));

    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(8))
            .value());

    EXPECT_FALSE(cell->is_valid());
    descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);
    ASSERT_TRUE(descriptor.is_cacheable());
    EXPECT_EQ(Value::from_smi(8),
              load_attr_from_plan(Value::from_oop(instance), descriptor.plan));
}

TEST(Attr, ClassReadDescriptorUsesCombinedMroValidityCell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> meta_name(
        context.vm().get_or_create_interned_string_value(L"Meta"));
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));
    ClassObject *meta = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), context.vm().type_class(), meta_name,
        ClassObject::class_inline_storage_slot_count, context.vm().type_class(),
        NativeLayoutId::ClassObject);
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta, cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(cls), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, descriptor.plan.kind);
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_EQ(
        cell,
        cls->current_mro_and_metaclass_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(nullptr, cls->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(1u, meta->attached_mro_shape_and_contents_validity_cell_count());

    EXPECT_TRUE(
        meta->set_own_property(
                context.thread(),
                context.vm().get_or_create_interned_string_value(L"other"),
                Value::from_smi(8))
            .value());

    EXPECT_FALSE(cell->is_valid());
}

TEST(Attr, ClassReadDescriptorMetaclassFallbackReloadsSlot)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> meta_name(
        context.vm().get_or_create_interned_string_value(L"Meta"));
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));
    ClassObject *meta = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), context.vm().type_class(), meta_name,
        ClassObject::class_inline_storage_slot_count, context.vm().type_class(),
        NativeLayoutId::ClassObject);
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta, cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(
        meta->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(cls), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, descriptor.plan.kind);
    EXPECT_TRUE(descriptor.is_cacheable());
    ASSERT_EQ(Value::from_smi(7),
              load_attr_from_plan(Value::from_oop(cls), descriptor.plan));
}

TEST(Attr, ClassReadDescriptorInvalidatesOnClassContentsWrite)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(cls), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, descriptor.plan.kind);
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    ASSERT_EQ(Value::from_smi(7),
              load_attr_from_plan(Value::from_oop(cls), descriptor.plan));

    Shape *shape = cls->get_shape();
    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(8))
            .value());
    EXPECT_EQ(shape, cls->get_shape());

    EXPECT_FALSE(cell->is_valid());
    EXPECT_EQ(
        nullptr,
        cls->current_mro_and_metaclass_mro_shape_and_contents_validity_cell());
    descriptor = resolve_attr_read_descriptor(context.thread(),
                                              Value::from_oop(cls), attr_name);
    ASSERT_TRUE(descriptor.is_cacheable());
    EXPECT_NE(cell, descriptor.lookup_validity_cell);
    EXPECT_EQ(Value::from_smi(8),
              load_attr_from_plan(Value::from_oop(cls), descriptor.plan));
}

TEST(Attr, ClassReadDescriptorInvalidatesOnBaseContentsWrite)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    EXPECT_TRUE(
        base->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(child), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, descriptor.plan.kind);
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_EQ(1u, base->attached_mro_shape_and_contents_validity_cell_count());
    ASSERT_EQ(Value::from_smi(7),
              load_attr_from_plan(Value::from_oop(child), descriptor.plan));

    Shape *shape = base->get_shape();
    EXPECT_TRUE(
        base->set_own_property(context.thread(), attr_name, Value::from_smi(8))
            .value());
    EXPECT_EQ(shape, base->get_shape());

    EXPECT_FALSE(cell->is_valid());
    EXPECT_EQ(0u, base->attached_mro_shape_and_contents_validity_cell_count());
    descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(child), attr_name);
    ASSERT_TRUE(descriptor.is_cacheable());
    EXPECT_NE(cell, descriptor.lookup_validity_cell);
    EXPECT_EQ(Value::from_smi(8),
              load_attr_from_plan(Value::from_oop(child), descriptor.plan));
}

TEST(Attr, ClassReadDescriptorInvalidatesOnBaseShapeChange)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    TValue<String> other_name(
        context.vm().get_or_create_interned_string_value(L"other"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    EXPECT_TRUE(
        base->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(child), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    ASSERT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_EQ(1u, base->attached_mro_shape_and_contents_validity_cell_count());

    EXPECT_TRUE(
        base->set_own_property(context.thread(), other_name, Value::from_smi(8))
            .value());

    EXPECT_FALSE(cell->is_valid());
    EXPECT_EQ(0u, base->attached_mro_shape_and_contents_validity_cell_count());
}

TEST(Attr, ClassReadDescriptorInvalidatesOnMetaclassContentsWrite)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> meta_name(
        context.vm().get_or_create_interned_string_value(L"Meta"));
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    TValue<String> meta_attr_name(
        context.vm().get_or_create_interned_string_value(L"meta_attr"));
    ClassObject *meta = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), context.vm().type_class(), meta_name,
        ClassObject::class_inline_storage_slot_count, context.vm().type_class(),
        NativeLayoutId::ClassObject);
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta, cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());
    EXPECT_TRUE(meta->set_own_property(context.thread(), meta_attr_name,
                                       Value::from_smi(1))
                    .value());

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(cls), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    ASSERT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_EQ(1u, meta->attached_mro_shape_and_contents_validity_cell_count());

    EXPECT_TRUE(meta->set_own_property(context.thread(), meta_attr_name,
                                       Value::from_smi(2))
                    .value());

    EXPECT_FALSE(cell->is_valid());
    EXPECT_EQ(0u, meta->attached_mro_shape_and_contents_validity_cell_count());
}

TEST(Attr, LoadAttrFallsBackToClassAndBaseMembers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> inherited_name(
        context.vm().get_or_create_interned_string_value(L"inherited"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    base->set_own_property(context.thread(), inherited_name, Value::from_smi(7))
        .value();
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);

    Instance *instance = context.thread()->make_internal_raw<Instance>(child);

    EXPECT_EQ(
        Value::from_smi(7),
        load_attr(context.thread(), Value::from_oop(instance), inherited_name));
    EXPECT_EQ(
        Value::from_smi(7),
        load_attr(context.thread(), Value::from_oop(child), inherited_name));
}

TEST(Attr, LoadAttrOnClassFallsBackToMetaclass)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> meta_name(
        context.vm().get_or_create_interned_string_value(L"Meta"));
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"meta_attr"));
    ClassObject *meta = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta_name,
        ClassObject::class_inline_storage_slot_count, context.vm().type_class(),
        NativeLayoutId::ClassObject);
    meta->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta, cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);

    EXPECT_EQ(Value::from_smi(7),
              load_attr(context.thread(), Value::from_oop(cls), attr_name));
}

TEST(Attr, LoadAttrOnClassPrefersClassPathOverMetaclass)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> meta_name(
        context.vm().get_or_create_interned_string_value(L"Meta"));
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"attr"));
    ClassObject *meta = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta_name,
        ClassObject::class_inline_storage_slot_count, context.vm().type_class(),
        NativeLayoutId::ClassObject);
    meta->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta, cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    cls->set_own_property(context.thread(), attr_name, Value::from_smi(11))
        .value();

    EXPECT_EQ(Value::from_smi(11),
              load_attr(context.thread(), Value::from_oop(cls), attr_name));
}

TEST(Attr, LoadAttrClassFallbackContinuesPastLatentDescriptor)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"attr"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    DescriptorFlags flags = descriptor_flag(DescriptorFlag::StableSlot);

    base->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();
    Shape *shape_with_attr = child->get_shape()->derive_transition(
        context.thread(), attr_name, ShapeTransitionVerb::Add, flags);
    child->set_shape(context.thread(), shape_with_attr);
    StorageLocation location =
        shape_with_attr->resolve_present_property(attr_name);
    ASSERT_TRUE(location.is_found());
    child->write_storage_location(context.thread(), location,
                                  Value::from_smi(8));
    EXPECT_TRUE(child->delete_own_property(context.thread(), attr_name));

    Instance *instance = context.thread()->make_internal_raw<Instance>(child);

    EXPECT_EQ(
        Value::from_smi(7),
        load_attr(context.thread(), Value::from_oop(instance), attr_name));
    EXPECT_EQ(Value::from_smi(7),
              load_attr(context.thread(), Value::from_oop(child), attr_name));
}

TEST(Attr, LoadAttrReturnsDunderClassForObjectBackedValues)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> dunder_class_name(
        context.vm().get_or_create_interned_string_value(L"__class__"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

    EXPECT_EQ(Value::not_present(),
              instance->get_own_property(dunder_class_name));
    EXPECT_EQ(Value::from_oop(cls),
              load_attr(context.thread(), Value::from_oop(instance),
                        dunder_class_name));

    EXPECT_EQ(
        Value::from_oop(context.vm().type_class()),
        load_attr(context.thread(), Value::from_oop(cls), dunder_class_name));

    TValue<String> string_value(
        context.vm().get_or_create_interned_string_value(L"hello"));
    EXPECT_EQ(Value::from_oop(context.vm().str_class()),
              load_attr(context.thread(), string_value.raw_value(),
                        dunder_class_name));
}

TEST(Attr, BuiltinInstancesExposeDunderClassThroughAttributeLookup)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    CodeObject *code = context.compile_file(L"def f():\n"
                                            L"    return 1\n");
    TValue<String> dunder_class_name(
        context.vm().get_or_create_interned_string_value(L"__class__"));

    TValue<String> string_value(
        context.vm().get_or_create_interned_string_value(L"hello"));
    List *list = context.thread()->make_object_raw<List>();
    Dict *dict = context.thread()->make_object_raw<Dict>(context.thread());
    Function *function = context.thread()->make_object_raw<Function>(
        TValue<CodeObject>::from_oop(code), Optional<TValue<String>>::none());
    RangeIterator *range_iterator =
        context.thread()->make_object_raw<RangeIterator>(
            TValue<SMI>::from_smi(0), TValue<SMI>::from_smi(3),
            TValue<SMI>::from_smi(1));

    struct BuiltinInstance
    {
        Value value;
        ClassObject *expected_class;
    };

    BuiltinInstance instances[] = {
        {string_value.raw_value(), context.vm().str_class()},
        {Value::from_oop(list), context.vm().list_class()},
        {Value::from_oop(dict), context.vm().dict_class()},
        {Value::from_oop(code), context.vm().code_class()},
        {Value::from_oop(function), context.vm().function_class()},
        {Value::from_oop(range_iterator), context.vm().range_iterator_class()},
    };

    for(const BuiltinInstance &instance: instances)
    {
        Object *object = instance.value.get_ptr<Object>();
        EXPECT_EQ(Value::not_present(),
                  object->get_own_property(dunder_class_name));
        EXPECT_EQ(
            Value::from_oop(instance.expected_class),
            load_attr(context.thread(), instance.value, dunder_class_name));
    }
}

TEST(Attr, InlineValuesExposeDunderClassThroughAttributeLookup)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> dunder_class_name =
        context.thread()->make_object_value<String>(L"__class__");

    struct InlineInstance
    {
        Value value;
        ClassObject *expected_class;
    };

    InlineInstance instances[] = {
        {Value::from_smi(1), context.vm().int_class()},
        {Value::True(), context.vm().bool_class()},
        {Value::False(), context.vm().bool_class()},
        {Value::None(), context.vm().none_type_class()},
    };

    for(const InlineInstance &instance: instances)
    {
        AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
            context.thread(), instance.value, dunder_class_name);
        ASSERT_TRUE(descriptor.is_found());
        EXPECT_FALSE(descriptor.is_cacheable());
        EXPECT_EQ(
            attribute_cache_blocker(AttributeCacheBlocker::InlineReceiver),
            descriptor.cache_blockers);
        EXPECT_EQ(Value::from_oop(instance.expected_class),
                  load_attr_from_plan(instance.value, descriptor.plan));
        EXPECT_EQ(
            Value::from_oop(instance.expected_class),
            load_attr(context.thread(), instance.value, dunder_class_name));
    }
}

TEST(Attr, BuiltinInstancesRejectUnsupportedAttributeWrites)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    CodeObject *code = context.compile_file(L"def f():\n"
                                            L"    return 1\n");
    StackRoot<TValue<String>> attr_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"custom"));
    StackRoot<TValue<String>> dunder_class_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"__class__"));

    TValue<String> string_value(
        context.vm().get_or_create_interned_string_value(L"hello"));
    List *list = context.thread()->make_object_raw<List>();
    Dict *dict = context.thread()->make_object_raw<Dict>(context.thread());
    Function *function = context.thread()->make_object_raw<Function>(
        TValue<CodeObject>::from_oop(code), Optional<TValue<String>>::none());
    RangeIterator *range_iterator =
        context.thread()->make_object_raw<RangeIterator>(
            TValue<SMI>::from_smi(0), TValue<SMI>::from_smi(3),
            TValue<SMI>::from_smi(1));

    StackRoot<Value> instances[] = {
        {context.thread(), string_value.raw_value()},
        {context.thread(), Value::from_oop(list)},
        {context.thread(), Value::from_oop(dict)},
        {context.thread(), Value::from_oop(code)},
        {context.thread(), Value::from_oop(function)},
        {context.thread(), Value::from_oop(range_iterator)},
    };

    for(const StackRoot<Value> &instance: instances)
    {
        StackRoot<Value> original_class(
            context.thread(),
            load_attr(context.thread(), instance, dunder_class_name));
        ASSERT_FALSE(original_class.value().is_not_present());

        EXPECT_FALSE(store_attr(context.thread(), instance, attr_name,
                                Value::from_smi(99))
                         .value());
        EXPECT_EQ(Value::not_present(),
                  load_attr(context.thread(), instance, attr_name));

        Expected<bool> assigned = store_attr(context.thread(), instance,
                                             dunder_class_name, Value::None());
        EXPECT_TRUE(assigned.has_exception());
        EXPECT_TRUE(context.thread()->has_pending_exception());
        context.thread()->clear_pending_exception();
        EXPECT_EQ(original_class.value(),
                  load_attr(context.thread(), instance, dunder_class_name));
    }
}

TEST(Attr, BuiltinTypeObjectsRejectUnsupportedAttributeWrites)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    StackRoot<TValue<String>> attr_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"custom"));
    StackRoot<Value> builtin_types[] = {
        {context.thread(), Value::from_oop(context.vm().type_class())},
        {context.thread(), Value::from_oop(context.vm().object_class())},
        {context.thread(), Value::from_oop(context.vm().str_class())},
        {context.thread(), Value::from_oop(context.vm().list_class())},
        {context.thread(), Value::from_oop(context.vm().dict_class())},
        {context.thread(), Value::from_oop(context.vm().function_class())},
        {context.thread(), Value::from_oop(context.vm().code_class())},
        {context.thread(),
         Value::from_oop(context.vm().range_iterator_class())},
    };

    for(const StackRoot<Value> &type: builtin_types)
    {
        EXPECT_FALSE(
            store_attr(context.thread(), type, attr_name, Value::from_smi(99))
                .value());
        EXPECT_EQ(Value::not_present(),
                  load_attr(context.thread(), type, attr_name));
    }
}

TEST(Attr, InlineValueReadDescriptorsAreNotCacheable)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> missing_name(
        context.vm().get_or_create_interned_string_value(L"missing"));

    AttributeReadDescriptor missing_descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::None(), missing_name);
    EXPECT_FALSE(missing_descriptor.is_found());
    EXPECT_FALSE(missing_descriptor.is_cacheable());
}

TEST(Attr, StoreAttrWritesInstanceOwnProperty)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    StackRoot<TValue<String>> attr_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    StackHeapRoot<Instance> instance(
        context.thread(), context.thread()->make_internal_raw<Instance>(cls));

    EXPECT_TRUE(store_attr(context.thread(), Value::from_oop(instance.get()),
                           attr_name, Value::from_smi(9))
                    .value());
    EXPECT_EQ(Value::from_smi(9),
              load_attr(context.thread(), Value::from_oop(instance.get()),
                        attr_name));
}

TEST(Attr, ReceiverSlotPlansExecuteAgainstCurrentReceiver)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *first = context.thread()->make_internal_raw<Instance>(cls);
    Instance *second = context.thread()->make_internal_raw<Instance>(cls);

    EXPECT_TRUE(
        first->set_own_property(context.thread(), attr_name, Value::from_smi(1))
            .value());
    EXPECT_TRUE(
        second
            ->set_own_property(context.thread(), attr_name, Value::from_smi(2))
            .value());
    ASSERT_EQ(first->get_shape(), second->get_shape());

    AttributeReadDescriptor read_descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(first), attr_name);
    ASSERT_TRUE(read_descriptor.is_found());
    ASSERT_EQ(AttributeReadPlanKind::ReceiverSlot, read_descriptor.plan.kind);
    ASSERT_EQ(nullptr, read_descriptor.plan.storage_owner);
    EXPECT_EQ(Value::from_smi(2), load_attr_from_plan(Value::from_oop(second),
                                                      read_descriptor.plan));

    AttributeWriteDescriptor write_descriptor = resolve_attr_write_descriptor(
        context.thread(), Value::from_oop(first), attr_name);
    ASSERT_TRUE(write_descriptor.is_found());
    EXPECT_EQ(attribute_cache_blocker(AttributeCacheBlocker::None),
              write_descriptor.cache_blockers);
    ASSERT_EQ(nullptr, write_descriptor.plan.storage_owner);
    EXPECT_TRUE(store_attr_from_plan(context.thread(), Value::from_oop(second),
                                     write_descriptor.plan, Value::from_smi(3))
                    .value());

    EXPECT_EQ(Value::from_smi(1),
              load_attr(context.thread(), Value::from_oop(first), attr_name));
    EXPECT_EQ(Value::from_smi(3),
              load_attr(context.thread(), Value::from_oop(second), attr_name));
}

TEST(Attr, StoreAttrWritesClassMember)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    StackRoot<TValue<String>> attr_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"value"));
    StackHeapRoot<ClassObject> cls(
        context.thread(),
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), cls_name, 2, context.vm().object_class(),
            NativeLayoutId::Instance));

    EXPECT_TRUE(store_attr(context.thread(), Value::from_oop(cls.get()),
                           attr_name, Value::from_smi(5))
                    .value());
    EXPECT_EQ(
        Value::from_smi(5),
        load_attr(context.thread(), Value::from_oop(cls.get()), attr_name));
}

TEST(Attr, ClassWriteDescriptorUsesMetaclassMroShapeAndContentsValidityCell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> meta_name(
        context.vm().get_or_create_interned_string_value(L"Meta"));
    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    TValue<String> descriptor_name(
        context.vm().get_or_create_interned_string_value(L"descriptor"));
    ClassObject *meta = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), context.vm().type_class(), meta_name,
        ClassObject::class_inline_storage_slot_count, context.vm().type_class(),
        NativeLayoutId::ClassObject);
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), meta, cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);

    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(1))
            .value());

    AttributeWriteDescriptor descriptor = resolve_attr_write_descriptor(
        context.thread(), Value::from_oop(cls), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_EQ(cell, meta->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(nullptr, cls->current_mro_shape_and_contents_validity_cell());

    EXPECT_TRUE(meta->set_own_property(context.thread(), descriptor_name,
                                       Value::from_smi(1))
                    .value());

    EXPECT_FALSE(cell->is_valid());
}

TEST(Attr, AttributeWriteDescriptorCarriesSupersededClassCacheBlockers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> descriptor_cls_name(
        context.vm().get_or_create_interned_string_value(L"Descriptor"));
    TValue<String> owner_cls_name(
        context.vm().get_or_create_interned_string_value(L"Owner"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));

    ClassObject *descriptor_cls =
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), descriptor_cls_name, 2,
            context.vm().object_class(), NativeLayoutId::Instance);
    Instance *descriptor =
        context.thread()->make_internal_raw<Instance>(descriptor_cls);
    ClassObject *owner_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), owner_cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    owner_cls
        ->set_own_property(context.thread(), attr_name,
                           Value::from_oop(descriptor))
        .value();

    Instance *instance =
        context.thread()->make_internal_raw<Instance>(owner_cls);
    AttributeWriteDescriptor missing_slot = resolve_attr_write_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);
    EXPECT_EQ(AttributeWriteStatus::NotFound, missing_slot.status);
    EXPECT_EQ(
        attribute_cache_blocker(AttributeCacheBlocker::MutableDescriptorType),
        missing_slot.cache_blockers);
    EXPECT_FALSE(missing_slot.is_cacheable());

    instance->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();

    AttributeWriteDescriptor write_descriptor = resolve_attr_write_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(write_descriptor.is_found());
    EXPECT_EQ(
        attribute_cache_blocker(AttributeCacheBlocker::MutableDescriptorType),
        write_descriptor.cache_blockers);
    EXPECT_EQ(nullptr, write_descriptor.lookup_validity_cell);
    EXPECT_FALSE(write_descriptor.is_cacheable());
    EXPECT_EQ(nullptr,
              owner_cls->current_mro_shape_and_contents_validity_cell());
}

TEST(Attr, AttributeWriteDescriptorCarriesClassDataDescriptorPlan)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> descriptor_cls_name(
        context.vm().get_or_create_interned_string_value(L"Descriptor"));
    TValue<String> owner_cls_name(
        context.vm().get_or_create_interned_string_value(L"Owner"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"field"));
    TValue<String> set_name(
        context.vm().get_or_create_interned_string_value(L"__set__"));

    ClassObject *descriptor_cls =
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), descriptor_cls_name, 2,
            context.vm().object_class(), NativeLayoutId::Instance);
    descriptor_cls
        ->set_own_property(context.thread(), set_name, Value::from_smi(1))
        .value();
    Instance *descriptor =
        context.thread()->make_internal_raw<Instance>(descriptor_cls);
    ClassObject *owner_cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), owner_cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    owner_cls
        ->set_own_property(context.thread(), attr_name,
                           Value::from_oop(descriptor))
        .value();

    Instance *instance =
        context.thread()->make_internal_raw<Instance>(owner_cls);
    instance->set_own_property(context.thread(), attr_name, Value::from_smi(7))
        .value();

    AttributeWriteDescriptor write_descriptor = resolve_attr_write_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    EXPECT_TRUE(write_descriptor.is_found());
    EXPECT_EQ(AttributeMutationPlanKind::DescriptorSet,
              write_descriptor.plan.kind);
    EXPECT_EQ(Value::from_oop(descriptor), write_descriptor.plan.descriptor);
    EXPECT_EQ(Value::from_smi(1), write_descriptor.plan.descriptor_hook);
    EXPECT_FALSE(write_descriptor.is_cacheable());
    EXPECT_EQ(
        Value::from_smi(7),
        load_attr(context.thread(), Value::from_oop(instance), attr_name));
}

TEST(Attr, AttributeWritesInvalidateLookupCellsForClassTargets)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

    ValidityCell *add_cell =
        cls->get_or_create_mro_shape_and_contents_validity_cell(
            context.thread());
    ASSERT_NE(nullptr, add_cell);
    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(5))
            .value());
    EXPECT_FALSE(add_cell->is_valid());
    EXPECT_EQ(nullptr, cls->current_mro_shape_and_contents_validity_cell());

    ValidityCell *update_cell =
        cls->get_or_create_mro_shape_and_contents_validity_cell(
            context.thread());
    ASSERT_NE(nullptr, update_cell);
    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, Value::from_smi(6))
            .value());
    EXPECT_FALSE(update_cell->is_valid());
    EXPECT_EQ(nullptr, cls->current_mro_shape_and_contents_validity_cell());

    ValidityCell *delete_cell =
        cls->get_or_create_mro_shape_and_contents_validity_cell(
            context.thread());
    ASSERT_NE(nullptr, delete_cell);
    EXPECT_TRUE(cls->delete_own_property(context.thread(), attr_name));
    EXPECT_FALSE(delete_cell->is_valid());
    EXPECT_EQ(nullptr, cls->current_mro_shape_and_contents_validity_cell());

    ValidityCell *instance_add_delete_cell =
        cls->get_or_create_mro_shape_and_contents_validity_cell(
            context.thread());
    ASSERT_NE(nullptr, instance_add_delete_cell);
    EXPECT_TRUE(
        instance
            ->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());
    EXPECT_TRUE(instance_add_delete_cell->is_valid());
    EXPECT_EQ(instance_add_delete_cell,
              cls->current_mro_shape_and_contents_validity_cell());

    EXPECT_TRUE(instance->delete_own_property(context.thread(), attr_name));
    EXPECT_TRUE(instance_add_delete_cell->is_valid());
    EXPECT_EQ(instance_add_delete_cell,
              cls->current_mro_shape_and_contents_validity_cell());
}

TEST(Attr, AttributeWriteDescriptorMissDoesNotCreateLookupValidityCell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(child);

    AttributeWriteDescriptor descriptor = resolve_attr_write_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    EXPECT_FALSE(descriptor.is_found());
    EXPECT_EQ(AttributeWriteStatus::NotFound, descriptor.status);
    EXPECT_EQ(attribute_cache_blocker(AttributeCacheBlocker::None),
              descriptor.cache_blockers);
    EXPECT_FALSE(descriptor.is_cacheable());
    EXPECT_EQ(nullptr, child->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(0u, base->attached_mro_shape_and_contents_validity_cell_count());
}

TEST(Attr, AttributeDeleteDescriptorMissDoesNotCreateLookupValidityCell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(child);

    AttributeDeleteDescriptor descriptor = resolve_attr_delete_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    EXPECT_FALSE(descriptor.is_found());
    EXPECT_EQ(AttributeDeleteStatus::NotFound, descriptor.status);
    EXPECT_EQ(attribute_cache_blocker(AttributeCacheBlocker::None),
              descriptor.cache_blockers);
    EXPECT_FALSE(descriptor.is_cacheable());
    EXPECT_EQ(nullptr, child->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(0u, base->attached_mro_shape_and_contents_validity_cell_count());
}

TEST(Attr, AttributeWriteDescriptorCarriesLookupValidityForDescriptorMiss)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    TValue<String> descriptor_name(
        context.vm().get_or_create_interned_string_value(L"descriptor"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(child);

    EXPECT_TRUE(
        instance
            ->set_own_property(context.thread(), attr_name, Value::from_smi(1))
            .value());
    EXPECT_EQ(nullptr, child->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(0u, base->attached_mro_shape_and_contents_validity_cell_count());

    AttributeWriteDescriptor descriptor = resolve_attr_write_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(attribute_cache_blocker(AttributeCacheBlocker::None),
              descriptor.cache_blockers);
    EXPECT_EQ(nullptr, descriptor.plan.storage_owner);
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_TRUE(cell->is_valid());
    EXPECT_EQ(cell, child->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(1u, base->attached_mro_shape_and_contents_validity_cell_count());

    EXPECT_TRUE(base->set_own_property(context.thread(), descriptor_name,
                                       Value::from_smi(1))
                    .value());

    EXPECT_FALSE(cell->is_valid());
}

TEST(Attr, AttributeDeleteDescriptorCarriesLookupValidityForOwnDelete)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    TValue<String> descriptor_name(
        context.vm().get_or_create_interned_string_value(L"descriptor"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(child);

    EXPECT_TRUE(
        instance
            ->set_own_property(context.thread(), attr_name, Value::from_smi(1))
            .value());
    Shape *shape_before_delete = instance->get_shape();

    AttributeDeleteDescriptor descriptor = resolve_attr_delete_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeMutationPlanKind::DeleteOwnProperty,
              descriptor.plan.kind);
    EXPECT_EQ(attribute_cache_blocker(AttributeCacheBlocker::None),
              descriptor.cache_blockers);
    EXPECT_TRUE(descriptor.is_cacheable());
    EXPECT_NE(shape_before_delete, descriptor.plan.next_shape);
    EXPECT_TRUE(descriptor.plan.storage_location().is_found());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_TRUE(cell->is_valid());
    EXPECT_EQ(cell, child->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(1u, base->attached_mro_shape_and_contents_validity_cell_count());

    EXPECT_TRUE(delete_attr_from_plan(
        context.thread(), Value::from_oop(instance), descriptor.plan));
    EXPECT_EQ(descriptor.plan.next_shape, instance->get_shape());
    EXPECT_TRUE(instance->get_own_property(attr_name).is_not_present());
    EXPECT_TRUE(cell->is_valid());

    EXPECT_TRUE(base->set_own_property(context.thread(), descriptor_name,
                                       Value::from_smi(1))
                    .value());

    EXPECT_FALSE(cell->is_valid());
}

TEST(Attr, InstanceOwnReadDescriptorCarriesLookupValidityCell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    TValue<String> descriptor_name(
        context.vm().get_or_create_interned_string_value(L"descriptor"));
    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    Instance *instance = context.thread()->make_internal_raw<Instance>(child);
    EXPECT_TRUE(
        instance
            ->set_own_property(context.thread(), attr_name, Value::from_smi(1))
            .value());

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::ReceiverSlot, descriptor.plan.kind);
    EXPECT_EQ(nullptr, descriptor.plan.storage_owner);
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);
    EXPECT_TRUE(cell->is_valid());
    EXPECT_EQ(cell, child->current_mro_shape_and_contents_validity_cell());
    EXPECT_EQ(1u, base->attached_mro_shape_and_contents_validity_cell_count());

    EXPECT_TRUE(base->set_own_property(context.thread(), descriptor_name,
                                       Value::from_smi(1))
                    .value());

    EXPECT_FALSE(cell->is_valid());
}

TEST(Attr, ShapePolicyCanDisallowInstanceAttributeAddDelete)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    ShapeFlags instance_shape_flags =
        shape_flag(ShapeFlag::DisallowAttributeAddDelete);
    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance, shape_flag(ShapeFlag::IsClassObject),
        instance_shape_flags);
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

    EXPECT_FALSE(
        instance
            ->set_own_property(context.thread(), attr_name, Value::from_smi(7))
            .value());
}

TEST(Attr, ClassMetadataAttributesAreReadonly)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    StackRoot<TValue<String>> cls_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> replacement_name(
        context.vm().get_or_create_interned_string_value(L"Replacement"));
    StackRoot<TValue<String>> dunder_name_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"__name__"));
    StackHeapRoot<ClassObject> cls(
        context.thread(),
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), cls_name, 2, context.vm().object_class(),
            NativeLayoutId::Instance));

    EXPECT_EQ(cls_name.raw_value(),
              load_attr(context.thread(), Value::from_oop(cls.get()),
                        dunder_name_name));
    EXPECT_FALSE(store_attr(context.thread(), Value::from_oop(cls.get()),
                            dunder_name_name, replacement_name.raw_value())
                     .value());
    EXPECT_EQ(cls_name.raw_value(),
              load_attr(context.thread(), Value::from_oop(cls.get()),
                        dunder_name_name));
}

TEST(Attr, StoreAttrChangesDunderClassAndRejectsUnsupportedInlineValues)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    StackRoot<TValue<String>> dunder_class_name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"__class__"));
    StackHeapRoot<ClassObject> cls(
        context.thread(),
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), cls_name, 2, context.vm().object_class(),
            NativeLayoutId::Instance));
    StackHeapRoot<ClassObject> other_cls(
        context.thread(),
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(), cls_name, 2, context.vm().object_class(),
            NativeLayoutId::Instance));
    StackHeapRoot<Instance> instance(
        context.thread(),
        context.thread()->make_internal_raw<Instance>(cls.get()));

    EXPECT_TRUE(store_attr(context.thread(), Value::from_oop(instance.get()),
                           dunder_class_name, Value::from_oop(other_cls.get()))
                    .value());
    EXPECT_EQ(Value::from_oop(other_cls.get()),
              load_attr(context.thread(), Value::from_oop(instance.get()),
                        dunder_class_name));
    EXPECT_TRUE(store_attr(context.thread(), Value::from_oop(instance.get()),
                           dunder_class_name, Value::from_oop(cls.get()))
                    .value());
    EXPECT_EQ(Value::from_oop(cls.get()),
              load_attr(context.thread(), Value::from_oop(instance.get()),
                        dunder_class_name));

    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    EXPECT_FALSE(store_attr(context.thread(), Value::from_smi(3), attr_name,
                            Value::from_smi(7))
                     .value());
}

TEST(Attr, LoadMethodBindsSelfOnlyForClassFunctions)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    StackHeapRoot<CodeObject> method_code(
        context.thread(), context.compile_file(L"def method(self):\n"
                                               L"    return self\n"));
    (void)context.thread()->run_clovervm_code_object(method_code.get());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> method_name(
        context.vm().get_or_create_interned_string_value(L"method"));
    TValue<String> value_name(
        context.vm().get_or_create_interned_string_value(L"value"));
    TValue<String> own_name(
        context.vm().get_or_create_interned_string_value(L"own"));

    Value method_value = load_module_global(
        context.thread(), method_code->get_defining_module().extract(),
        method_name);

    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    cls->set_own_property(context.thread(), method_name, method_value).value();
    cls->set_own_property(context.thread(), value_name, Value::from_smi(42))
        .value();

    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);
    instance->set_own_property(context.thread(), own_name, Value::from_smi(43))
        .value();

    Value callable = Value::not_present();
    Value self = Value::not_present();

    ASSERT_TRUE(load_method(context.thread(), Value::from_oop(instance),
                            method_name, callable, self));
    EXPECT_EQ(method_value, callable);
    EXPECT_EQ(Value::from_oop(instance), self);

    ASSERT_TRUE(load_method(context.thread(), Value::from_oop(instance),
                            value_name, callable, self));
    EXPECT_EQ(Value::from_smi(42), callable);
    EXPECT_TRUE(self.is_not_present());

    ASSERT_TRUE(load_method(context.thread(), Value::from_oop(instance),
                            own_name, callable, self));
    EXPECT_EQ(Value::from_smi(43), callable);
    EXPECT_TRUE(self.is_not_present());
}

TEST(Attr, ClassFunctionMethodPlanInvalidatesOnClassContentsWrite)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    StackHeapRoot<CodeObject> method_code(
        context.thread(), context.compile_file(L"def first(self):\n"
                                               L"    return self\n"
                                               L"def second(self):\n"
                                               L"    return self\n"));
    (void)context.thread()->run_clovervm_code_object(method_code.get());

    TValue<String> cls_name(
        context.vm().get_or_create_interned_string_value(L"Cls"));
    TValue<String> first_method_name(
        context.vm().get_or_create_interned_string_value(L"first"));
    TValue<String> second_method_name(
        context.vm().get_or_create_interned_string_value(L"second"));
    TValue<String> attr_name(
        context.vm().get_or_create_interned_string_value(L"method"));

    Value first_method = load_module_global(
        context.thread(), method_code->get_defining_module().extract(),
        first_method_name);
    Value second_method = load_module_global(
        context.thread(), method_code->get_defining_module().extract(),
        second_method_name);

    ClassObject *cls = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), cls_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(cls->set_own_property(context.thread(), attr_name, first_method)
                    .value());
    Instance *instance = context.thread()->make_internal_raw<Instance>(cls);

    AttributeReadDescriptor descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(AttributeReadPlanKind::BindFunctionReceiver,
              descriptor.plan.kind);
    EXPECT_TRUE(descriptor.is_cacheable());
    ValidityCell *cell = descriptor.lookup_validity_cell;
    ASSERT_NE(nullptr, cell);

    Value callable = Value::not_present();
    Value self = Value::not_present();
    ASSERT_TRUE(load_method_from_plan(Value::from_oop(instance),
                                      descriptor.plan, callable, self));
    EXPECT_EQ(first_method, callable);
    EXPECT_EQ(Value::from_oop(instance), self);

    EXPECT_TRUE(
        cls->set_own_property(context.thread(), attr_name, second_method)
            .value());

    EXPECT_FALSE(cell->is_valid());
    descriptor = resolve_attr_read_descriptor(
        context.thread(), Value::from_oop(instance), attr_name);
    ASSERT_TRUE(descriptor.is_cacheable());
    EXPECT_EQ(AttributeReadPlanKind::BindFunctionReceiver,
              descriptor.plan.kind);
    ASSERT_TRUE(load_method_from_plan(Value::from_oop(instance),
                                      descriptor.plan, callable, self));
    EXPECT_EQ(second_method, callable);
    EXPECT_EQ(Value::from_oop(instance), self);
}

TEST(Attr, ReflectedPrioritySpecialMethodFindsOverrideBeforeAlternateClass)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> reflected_name(
        context.vm().get_or_create_interned_string_value(L"__radd__"));

    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);
    EXPECT_TRUE(child
                    ->set_own_property(context.thread(), reflected_name,
                                       Value::from_smi(42))
                    .value());

    Instance *base_instance =
        context.thread()->make_internal_raw<Instance>(base);
    Instance *child_instance =
        context.thread()->make_internal_raw<Instance>(child);

    AttributeReadDescriptor descriptor =
        resolve_reflected_priority_special_method_read_descriptor(
            context.thread(), Value::from_oop(child_instance),
            Value::from_oop(base_instance), reflected_name);

    ASSERT_TRUE(descriptor.is_found());
    EXPECT_EQ(Value::from_smi(42), descriptor.lookup_value);
    EXPECT_EQ(child, descriptor.plan.storage_owner);
    EXPECT_EQ(child->current_mro_shape_and_contents_validity_cell(),
              descriptor.lookup_validity_cell);
}

TEST(Attr, ReflectedPrioritySpecialMethodStopsAtAlternateClass)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> base_name(
        context.vm().get_or_create_interned_string_value(L"Base"));
    TValue<String> child_name(
        context.vm().get_or_create_interned_string_value(L"Child"));
    TValue<String> reflected_name(
        context.vm().get_or_create_interned_string_value(L"__radd__"));

    ClassObject *base = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), base_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(base->set_own_property(context.thread(), reflected_name,
                                       Value::from_smi(13))
                    .value());
    ClassObject *child = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), child_name, 2, base, NativeLayoutId::Instance);

    Instance *base_instance =
        context.thread()->make_internal_raw<Instance>(base);
    Instance *child_instance =
        context.thread()->make_internal_raw<Instance>(child);

    AttributeReadDescriptor descriptor =
        resolve_reflected_priority_special_method_read_descriptor(
            context.thread(), Value::from_oop(child_instance),
            Value::from_oop(base_instance), reflected_name);

    EXPECT_FALSE(descriptor.is_found());
}

TEST(Attr, ReflectedPrioritySpecialMethodRequiresAlternateClassInMro)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    TValue<String> alternate_name(
        context.vm().get_or_create_interned_string_value(L"Alternate"));
    TValue<String> receiver_name(
        context.vm().get_or_create_interned_string_value(L"Receiver"));
    TValue<String> reflected_name(
        context.vm().get_or_create_interned_string_value(L"__radd__"));

    ClassObject *alternate = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), alternate_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    ClassObject *receiver = context.thread()->make_internal_raw<ClassObject>(
        context.thread(), receiver_name, 2, context.vm().object_class(),
        NativeLayoutId::Instance);
    EXPECT_TRUE(receiver
                    ->set_own_property(context.thread(), reflected_name,
                                       Value::from_smi(99))
                    .value());

    Instance *alternate_instance =
        context.thread()->make_internal_raw<Instance>(alternate);
    Instance *receiver_instance =
        context.thread()->make_internal_raw<Instance>(receiver);

    AttributeReadDescriptor descriptor =
        resolve_reflected_priority_special_method_read_descriptor(
            context.thread(), Value::from_oop(receiver_instance),
            Value::from_oop(alternate_instance), reflected_name);

    EXPECT_FALSE(descriptor.is_found());
}

TEST(Attr, ClassMutationFailurePropagatesThroughOwnPropertyApis)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    StackRoot<TValue<String>> name(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"__class__"));
    StackHeapRoot<ClassObject> cls(
        context.thread(),
        context.thread()->make_internal_raw<ClassObject>(
            context.thread(),
            context.vm().get_or_create_interned_string_value(L"Owner"), 2,
            context.vm().object_class(), NativeLayoutId::Instance));

    for(int operation = 0; operation < 3; ++operation)
    {
        Value replacement = Value::from_oop(context.vm().object_class());
        Expected<bool> result =
            operation == 0
                ? cls->set_own_property(context.thread(), name, replacement)
            : operation == 1
                ? cls->set_existing_own_property(context.thread(), name,
                                                 replacement)
                : store_attr(context.thread(), Value::from_oop(cls.get()), name,
                             replacement);
        ASSERT_TRUE(result.has_exception());
        ASSERT_TRUE(context.thread()->has_pending_exception());
        TValue<Exception> exception =
            context.thread()->pending_exception_object();
        EXPECT_STREQ(
            L"TypeError",
            string_as_wchar_t(
                exception.extract()->get_shape()->get_class()->get_name()));
        EXPECT_STREQ(
            L"__class__ assignment only supported for mutable types or "
            L"ModuleType subclasses",
            string_as_wchar_t(test::native_exception_message(exception)));
        EXPECT_EQ(context.vm().type_class(), cls->get_shape()->get_class());
        context.thread()->clear_pending_exception();
    }
}
