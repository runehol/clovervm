#ifndef CL_ATTRIBUTE_DESCRIPTOR_H
#define CL_ATTRIBUTE_DESCRIPTOR_H

#include "object_model/function_call_adaptation.h"
#include "object_model/shape_descriptor.h"
#include "object_model/value.h"
#include <cassert>
#include <cstdint>

namespace cl
{
    class ClassObject;
    class Shape;
    class ValidityCell;
    class Object;

    enum class AttributeReadStatus : uint8_t
    {
        Found = 0,
        NotFound,
        NonObjectReceiver,
        Error,
    };

    static_assert(static_cast<uint8_t>(AttributeReadStatus::Found) == 0);

    enum class AttributeWriteStatus : uint8_t
    {
        Found = 0,
        NotFound,
        AlreadyExists,
        ReadOnly,
        Disallowed,
        NonObjectReceiver,
        Error,
    };

    static_assert(static_cast<uint8_t>(AttributeWriteStatus::Found) == 0);

    enum class AttributeDeleteStatus : uint8_t
    {
        Found = 0,
        NotFound,
        ReadOnly,
        Disallowed,
        NonObjectReceiver,
        Error,
    };

    static_assert(static_cast<uint8_t>(AttributeDeleteStatus::Found) == 0);

    enum class AttributeMutationPlanKind : uint8_t
    {
        StoreExisting,
        AddOwnProperty,
        DeleteOwnProperty,
        ChangeClass,
        DescriptorSet,
        DescriptorDelete,
        ExactPropertySet,
    };

    enum class AttributeReadPlanPath : uint8_t
    {
        ReceiverOwnProperty,
        InstanceClassChain,
        ClassObjectChain,
        MetaclassChain,
    };

    enum class AttributeReadPlanKind : uint8_t
    {
        ReceiverSlot,
        ConstantValue,
        BindFunctionReceiver,
        DataDescriptorGet,
        NonDataDescriptorGet,
        StaticMethodGet,
        ExactPropertyGet,
    };

    enum class AttributeCacheBlocker : uint16_t
    {
        None = 0,
        MutableDescriptorType = 1 << 0,
        CustomGetAttribute = 1 << 1,
        MissingLookupCell = 1 << 2,
        UnsupportedDescriptorKind = 1 << 3,
        InlineReceiver = 1 << 4,
    };

    using AttributeCacheBlockers = uint16_t;

    constexpr AttributeCacheBlockers
    attribute_cache_blocker(AttributeCacheBlocker blocker)
    {
        return static_cast<AttributeCacheBlockers>(blocker);
    }

    constexpr AttributeCacheBlockers
    attribute_cache_blockers(AttributeCacheBlockers left,
                             AttributeCacheBlocker right)
    {
        return left | attribute_cache_blocker(right);
    }

    constexpr bool
    attribute_cache_blockers_are_none(AttributeCacheBlockers blockers)
    {
        return blockers == attribute_cache_blocker(AttributeCacheBlocker::None);
    }

    struct AttributeBindingContext
    {
        Value self;
        const ClassObject *owner;

        static AttributeBindingContext none()
        {
            return AttributeBindingContext{Value::None(), nullptr};
        }
    };

    class AttributeReadPlan
    {
    public:
        AttributeReadPlanPath path;
        AttributeReadPlanKind kind;
        FunctionCallAdaptation adaptation;
        const Object *storage_owner;
        StorageLocation storage_location;
        Value constant_or_getter;  // Interpreted according to kind.

        constexpr bool splits_method_binding() const
        {
            return kind == AttributeReadPlanKind::BindFunctionReceiver ||
                   kind == AttributeReadPlanKind::StaticMethodGet;
        }

        constexpr bool is_data_descriptor_get() const
        {
            return kind == AttributeReadPlanKind::DataDescriptorGet ||
                   kind == AttributeReadPlanKind::ExactPropertyGet;
        }

        constexpr bool is_descriptor_get() const
        {
            return is_data_descriptor_get() ||
                   kind == AttributeReadPlanKind::NonDataDescriptorGet ||
                   kind == AttributeReadPlanKind::StaticMethodGet;
        }

        constexpr bool needs_getter_for_value_read() const
        {
            return is_descriptor_get() ||
                   kind == AttributeReadPlanKind::BindFunctionReceiver;
        }

        static AttributeReadPlan from_storage(AttributeReadPlanPath path,
                                              AttributeReadPlanKind kind,
                                              const Object *storage_owner,
                                              StorageLocation location)
        {
            return AttributeReadPlan{
                path,          kind,     FunctionCallAdaptation::FixedArity,
                storage_owner, location, Value::not_present()};
        }

        static AttributeReadPlan constant(Value value)
        {
            return AttributeReadPlan{AttributeReadPlanPath::ReceiverOwnProperty,
                                     AttributeReadPlanKind::ConstantValue,
                                     FunctionCallAdaptation::FixedArity,
                                     nullptr,
                                     StorageLocation::not_found(),
                                     value};
        }
    };

    class AttributeReadDescriptor
    {
    public:
        AttributeReadStatus status;
        AttributeReadPlan plan;
        Value lookup_value;
        ValidityCell *lookup_validity_cell;
        AttributeCacheBlockers cache_blockers;
        // Non-function __get__ entries require the uncached call path.
        Value generic_getter = Value::not_present();

        static AttributeReadDescriptor not_found()
        {
            return AttributeReadDescriptor{
                AttributeReadStatus::NotFound,
                AttributeReadPlan::from_storage(
                    AttributeReadPlanPath::ReceiverOwnProperty,
                    AttributeReadPlanKind::ReceiverSlot, nullptr,
                    StorageLocation::not_found()),
                Value::not_present(), nullptr,
                attribute_cache_blocker(AttributeCacheBlocker::None)};
        }

        static AttributeReadDescriptor non_object_receiver()
        {
            AttributeReadDescriptor descriptor = not_found();
            descriptor.status = AttributeReadStatus::NonObjectReceiver;
            return descriptor;
        }

        static AttributeReadDescriptor
        found(AttributeReadPlan plan, Value lookup_value,
              AttributeCacheBlockers cache_blockers =
                  attribute_cache_blocker(AttributeCacheBlocker::None),
              ValidityCell *lookup_validity_cell = nullptr)
        {
            return AttributeReadDescriptor{AttributeReadStatus::Found, plan,
                                           lookup_value, lookup_validity_cell,
                                           cache_blockers};
        }

        bool is_found() const { return status == AttributeReadStatus::Found; }

        bool is_cacheable() const { return lookup_validity_cell != nullptr; }
    };

    class AttributeMutationPlan
    {
    public:
        union
        {
            Object *storage_owner;
            Shape *next_shape;
            Value descriptor;
        };
        int32_t physical_idx;
        StorageKind storage_kind;
        AttributeMutationPlanKind kind;
        FunctionCallAdaptation adaptation = FunctionCallAdaptation::FixedArity;
        Value descriptor_hook = Value::not_present();

        static AttributeMutationPlan store_existing(Object *storage_owner,
                                                    StorageLocation location)
        {
            AttributeMutationPlan plan;
            plan.storage_owner = storage_owner;
            plan.physical_idx = location.physical_idx;
            plan.storage_kind = location.kind;
            plan.kind = AttributeMutationPlanKind::StoreExisting;
            return plan;
        }

        static AttributeMutationPlan add_own_property(Shape *next_shape,
                                                      StorageLocation location)
        {
            assert(location.kind == StorageKind::Inline);
            AttributeMutationPlan plan;
            plan.next_shape = next_shape;
            plan.physical_idx = location.physical_idx;
            plan.storage_kind = location.kind;
            plan.kind = AttributeMutationPlanKind::AddOwnProperty;
            return plan;
        }

        static AttributeMutationPlan
        delete_own_property(Shape *next_shape, StorageLocation location)
        {
            AttributeMutationPlan plan;
            plan.next_shape = next_shape;
            plan.physical_idx = location.physical_idx;
            plan.storage_kind = location.kind;
            plan.kind = AttributeMutationPlanKind::DeleteOwnProperty;
            return plan;
        }

        static AttributeMutationPlan change_class()
        {
            AttributeMutationPlan plan;
            plan.next_shape = nullptr;
            plan.physical_idx = -1;
            plan.storage_kind = StorageKind::Inline;
            plan.kind = AttributeMutationPlanKind::ChangeClass;
            return plan;
        }

        static AttributeMutationPlan
        descriptor_mutation(AttributeMutationPlanKind kind, Value descriptor,
                            Value hook)
        {
            assert(kind == AttributeMutationPlanKind::DescriptorSet ||
                   kind == AttributeMutationPlanKind::DescriptorDelete ||
                   kind == AttributeMutationPlanKind::ExactPropertySet);
            AttributeMutationPlan plan;
            plan.descriptor = descriptor;
            plan.physical_idx = -1;
            plan.storage_kind = StorageKind::Inline;
            plan.kind = kind;
            plan.descriptor_hook = hook;
            return plan;
        }

        StorageLocation storage_location() const
        {
            return StorageLocation{physical_idx, storage_kind};
        }

        bool is_add_own_property() const
        {
            return kind == AttributeMutationPlanKind::AddOwnProperty;
        }

        bool is_delete_own_property() const
        {
            return kind == AttributeMutationPlanKind::DeleteOwnProperty;
        }

        bool is_change_class() const
        {
            return kind == AttributeMutationPlanKind::ChangeClass;
        }

        bool is_descriptor_set() const
        {
            return kind == AttributeMutationPlanKind::DescriptorSet ||
                   kind == AttributeMutationPlanKind::ExactPropertySet;
        }

        bool is_descriptor_delete() const
        {
            return kind == AttributeMutationPlanKind::DescriptorDelete;
        }
    };

    static_assert(sizeof(AttributeMutationPlan) == 24,
                  "AttributeMutationPlan should stay compact");

    class AttributeWriteDescriptor
    {
    public:
        AttributeWriteStatus status;
        AttributeMutationPlan plan;
        ValidityCell *lookup_validity_cell;
        AttributeCacheBlockers cache_blockers;

        static AttributeWriteDescriptor not_found()
        {
            return AttributeWriteDescriptor{
                AttributeWriteStatus::NotFound,
                AttributeMutationPlan::store_existing(
                    nullptr, StorageLocation::not_found()),
                nullptr, attribute_cache_blocker(AttributeCacheBlocker::None)};
        }

        static AttributeWriteDescriptor already_exists()
        {
            AttributeWriteDescriptor descriptor = not_found();
            descriptor.status = AttributeWriteStatus::AlreadyExists;
            return descriptor;
        }

        static AttributeWriteDescriptor read_only()
        {
            AttributeWriteDescriptor descriptor = not_found();
            descriptor.status = AttributeWriteStatus::ReadOnly;
            return descriptor;
        }

        static AttributeWriteDescriptor disallowed()
        {
            AttributeWriteDescriptor descriptor = not_found();
            descriptor.status = AttributeWriteStatus::Disallowed;
            return descriptor;
        }

        static AttributeWriteDescriptor non_object_receiver()
        {
            AttributeWriteDescriptor descriptor = not_found();
            descriptor.status = AttributeWriteStatus::NonObjectReceiver;
            return descriptor;
        }

        static AttributeWriteDescriptor
        found(AttributeMutationPlan plan,
              ValidityCell *lookup_validity_cell = nullptr)
        {
            return AttributeWriteDescriptor{
                AttributeWriteStatus::Found, plan, lookup_validity_cell,
                attribute_cache_blocker(AttributeCacheBlocker::None)};
        }

        bool is_found() const { return status == AttributeWriteStatus::Found; }
        bool is_cacheable() const { return lookup_validity_cell != nullptr; }
    };

    class AttributeDeleteDescriptor
    {
    public:
        AttributeDeleteStatus status;
        AttributeMutationPlan plan;
        ValidityCell *lookup_validity_cell;
        AttributeCacheBlockers cache_blockers;

        static AttributeDeleteDescriptor not_found()
        {
            return AttributeDeleteDescriptor{
                AttributeDeleteStatus::NotFound,
                AttributeMutationPlan::store_existing(
                    nullptr, StorageLocation::not_found()),
                nullptr, attribute_cache_blocker(AttributeCacheBlocker::None)};
        }

        static AttributeDeleteDescriptor read_only()
        {
            AttributeDeleteDescriptor descriptor = not_found();
            descriptor.status = AttributeDeleteStatus::ReadOnly;
            return descriptor;
        }

        static AttributeDeleteDescriptor disallowed()
        {
            AttributeDeleteDescriptor descriptor = not_found();
            descriptor.status = AttributeDeleteStatus::Disallowed;
            return descriptor;
        }

        static AttributeDeleteDescriptor non_object_receiver()
        {
            AttributeDeleteDescriptor descriptor = not_found();
            descriptor.status = AttributeDeleteStatus::NonObjectReceiver;
            return descriptor;
        }

        static AttributeDeleteDescriptor
        found(AttributeMutationPlan plan,
              ValidityCell *lookup_validity_cell = nullptr)
        {
            return AttributeDeleteDescriptor{
                AttributeDeleteStatus::Found, plan, lookup_validity_cell,
                attribute_cache_blocker(AttributeCacheBlocker::None)};
        }

        bool is_found() const { return status == AttributeDeleteStatus::Found; }
        bool is_cacheable() const { return lookup_validity_cell != nullptr; }
    };

}  // namespace cl

#endif  // CL_ATTRIBUTE_DESCRIPTOR_H
