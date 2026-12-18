#ifndef CL_ATTR_H
#define CL_ATTR_H

#include "object_model/attribute_descriptor.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <cstddef>
#include <cstdint>

namespace cl
{
    class Object;
    class ThreadState;

    struct DescriptorGetCall
    {
        Value getter;
        Value descriptor;
        Value object;
        Value owner;
    };

    struct AttributeMappingEntry
    {
        Value key;
        Value value;
    };

    AttributeReadDescriptor resolve_attr_read_descriptor(ThreadState *thread,
                                                         Value obj,
                                                         TValue<String> name);
    AttributeReadDescriptor
    resolve_attr_value_read_descriptor(ThreadState *thread, Value obj,
                                       TValue<String> name);
    DescriptorGetCall
    prepare_descriptor_get_call(ThreadState *thread, Value receiver,
                                const AttributeReadDescriptor &read);
    AttributeReadDescriptor
    resolve_special_method_read_descriptor(ThreadState *thread, Value obj,
                                           TValue<String> name);
    bool is_callable(ThreadState *thread, Value obj);
    AttributeReadDescriptor
    resolve_reflected_priority_special_method_read_descriptor(
        ThreadState *thread, Value receiver, Value alternate,
        TValue<String> name);
    Value load_attr_from_plan(Value receiver, const AttributeReadPlan &plan);
    bool load_method_from_plan(Value receiver, const AttributeReadPlan &plan,
                               Value &callable_out, Value &self_out);
    AttributeWriteDescriptor resolve_attr_write_descriptor(ThreadState *thread,
                                                           Value obj,
                                                           TValue<String> name);
    AttributeDeleteDescriptor
    resolve_attr_delete_descriptor(ThreadState *thread, Value obj,
                                   TValue<String> name);
    [[nodiscard]] Expected<bool>
    store_attr_from_plan(ThreadState *thread, Value receiver,
                         const AttributeMutationPlan &plan, Value value);
    bool delete_attr_from_plan(ThreadState *thread, Value receiver,
                               const AttributeMutationPlan &plan);
    // Helpers for live slot-backed attribute mappings such as globals() and
    // obj.__dict__. These expose own stored namespace entries only, not normal
    // attribute lookup results from synthetic descriptors, descriptors, or MRO
    // traversal.
    bool descriptor_is_attribute_mapping_entry(DescriptorInfo info);
    bool own_attribute_mapping_entry_at(Object *object, uint32_t descriptor_idx,
                                        AttributeMappingEntry &entry);
    Value load_own_attribute_mapping_entry(ThreadState *thread, Object *object,
                                           TValue<String> name);
    size_t count_own_attribute_mapping_entries(Object *object);
    Value load_attr(ThreadState *thread, Value obj, TValue<String> name);
    [[nodiscard]] Expected<bool> store_attr(ThreadState *thread, Value obj,
                                            TValue<String> name, Value value);
    [[nodiscard]] Expected<bool> delete_attr(ThreadState *thread, Value obj,
                                             TValue<String> name);
    bool load_method(ThreadState *thread, Value obj, TValue<String> name,
                     Value &callable_out, Value &self_out);
}  // namespace cl

#endif  // CL_ATTR_H
