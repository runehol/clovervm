#ifndef CL_ATTRIBUTE_CACHE_H
#define CL_ATTRIBUTE_CACHE_H

#include "object_model/attribute_descriptor.h"
#include "object_model/object.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "object_model/value.h"

namespace cl
{
    class ThreadState;
    class CodeObject;

    class AttributeReadInlineCache
    {
    public:
        Shape *receiver_shape = nullptr;
        ValidityCell *lookup_validity_cell = nullptr;
        AttributeReadPlan plan = AttributeReadDescriptor::not_found().plan;

        ALWAYSINLINE bool matches(Value receiver) const
        {
            return receiver.is_ptr() && receiver_shape != nullptr &&
                   receiver.get_ptr<Object>()->get_shape() == receiver_shape &&
                   lookup_validity_cell != nullptr &&
                   lookup_validity_cell->is_valid();
        }

        void populate(ThreadState *thread, CodeObject *owner, Value receiver,
                      const AttributeReadDescriptor &descriptor);

        void clear()
        {
            receiver_shape = nullptr;
            lookup_validity_cell = nullptr;
            plan = AttributeReadDescriptor::not_found().plan;
        }
    };

    static_assert(sizeof(AttributeReadInlineCache) == 48,
                  "AttributeReadInlineCache should stay compact");

    class AttributeMutationInlineCache
    {
    public:
        Shape *receiver_shape = nullptr;
        ValidityCell *lookup_validity_cell = nullptr;
        AttributeMutationPlan plan = AttributeWriteDescriptor::not_found().plan;

        ALWAYSINLINE bool matches(Value receiver) const
        {
            return receiver.is_ptr() && receiver_shape != nullptr &&
                   receiver.get_ptr<Object>()->get_shape() == receiver_shape &&
                   lookup_validity_cell != nullptr &&
                   lookup_validity_cell->is_valid();
        }

        void populate(ThreadState *thread, CodeObject *owner, Value receiver,
                      const AttributeWriteDescriptor &descriptor);

        void populate(ThreadState *thread, CodeObject *owner, Value receiver,
                      const AttributeDeleteDescriptor &descriptor);

        void populate(ThreadState *thread, CodeObject *owner, Value receiver,
                      AttributeMutationPlan mutation_plan,
                      ValidityCell *validity_cell);

        void clear()
        {
            receiver_shape = nullptr;
            lookup_validity_cell = nullptr;
            plan = AttributeWriteDescriptor::not_found().plan;
        }
    };

    static_assert(sizeof(AttributeMutationInlineCache) == 40,
                  "AttributeMutationInlineCache should stay compact");

}  // namespace cl

#endif  // CL_ATTRIBUTE_CACHE_H
