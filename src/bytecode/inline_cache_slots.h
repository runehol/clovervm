#ifndef CL_INLINE_CACHE_SLOTS_H
#define CL_INLINE_CACHE_SLOTS_H

#include "bytecode/code_object.h"
#include <cassert>

namespace cl::inline_cache_detail
{
    // Both tracing and weak repair must select the same active fields.
    // Owned expanded-call keyword names are always scanned by CodeObject.
    inline void visit_fields(AttributeReadInlineCache &cache, auto &visitor)
    {
        visitor.target(cache.receiver_shape);
        visitor.target(cache.lookup_validity_cell);
        switch(cache.plan.kind)
        {
            case AttributeReadPlanKind::ConstantValue:
                visitor.value(cache.plan.constant_or_getter);
                return;
            case AttributeReadPlanKind::ReceiverSlot:
                visitor.target(cache.plan.storage_owner);
                return;
            case AttributeReadPlanKind::BindFunctionReceiver:
            case AttributeReadPlanKind::DataDescriptorGet:
            case AttributeReadPlanKind::NonDataDescriptorGet:
            case AttributeReadPlanKind::StaticMethodGet:
            case AttributeReadPlanKind::ExactPropertyGet:
                visitor.target(cache.plan.storage_owner);
                visitor.value(cache.plan.constant_or_getter);
                return;
        }
        assert(false && "invalid attribute read plan kind");
        __builtin_unreachable();
    }

    inline void visit_fields(AttributeMutationInlineCache &cache, auto &visitor)
    {
        visitor.target(cache.receiver_shape);
        visitor.target(cache.lookup_validity_cell);
        switch(cache.plan.kind)
        {
            case AttributeMutationPlanKind::StoreExisting:
                visitor.target(cache.plan.storage_owner);
                return;
            case AttributeMutationPlanKind::AddOwnProperty:
            case AttributeMutationPlanKind::DeleteOwnProperty:
                visitor.target(cache.plan.next_shape);
                return;
            case AttributeMutationPlanKind::ChangeClass:
                return;
            case AttributeMutationPlanKind::DescriptorSet:
            case AttributeMutationPlanKind::DescriptorDelete:
            case AttributeMutationPlanKind::ExactPropertySet:
                visitor.value(cache.plan.descriptor);
                visitor.value(cache.plan.descriptor_hook);
                return;
        }
        assert(false && "invalid attribute mutation plan kind");
        __builtin_unreachable();
    }

    inline void visit_fields(ModuleGlobalReadInlineCache &cache, auto &visitor)
    {
        visitor.target(cache.lookup_validity_cell);
        visitor.target(cache.slot.storage_owner);
    }

    inline void visit_fields(ModuleGlobalMutationInlineCache &cache,
                             auto &visitor)
    {
        visitor.target(cache.lookup_validity_cell);
        visitor.target(cache.store_existing.storage_owner);
    }

    inline void visit_fields(FunctionCallInlineCache &cache, auto &visitor)
    {
        visitor.target(cache.guard.identity);
        visitor.target(cache.function);
        visitor.target(cache.code_object);
        visitor.target(cache.guard.validity_cell);
    }

    inline void visit_fields(KeywordCallInlineCache &cache, auto &visitor)
    {
        visitor.target(cache.guard.identity);
        visitor.target(cache.function);
        visitor.target(cache.code_object);
        visitor.target(cache.guard.validity_cell);
    }

    inline void visit_fields(ExpandedCallInlineCache &cache, auto &visitor)
    {
        visitor.target(cache.guard.identity);
        visitor.target(cache.function);
        visitor.target(cache.guard.validity_cell);
    }

    inline void visit_fields(OperatorInlineCache &cache, auto &visitor)
    {
        for(ShapeKey &key: cache.operand_shape_keys)
        {
            visitor.key(key);
        }
        for(ValidityCell *&cell: cache.operand_lookup_validity_cells)
        {
            visitor.target(cell);
        }
        visitor.target(cache.function);
        visitor.target(cache.code_object);
    }

    template <typename Visitor>
    void visit_entries(InlineCacheTables &caches, Visitor &&visitor)
    {
        auto visit_table = [&](auto &table) {
            for(auto &entry: table)
                visitor(entry);
        };
        visit_table(caches.attribute_read_caches);
        visit_table(caches.attribute_mutation_caches);
        visit_table(caches.module_global_read_caches);
        visit_table(caches.module_global_mutation_caches);
        visit_table(caches.function_call_caches);
        visit_table(caches.keyword_call_caches);
        visit_table(caches.expanded_call_caches);
        visit_table(caches.operator_caches);
    }
}  // namespace cl::inline_cache_detail

#endif  // CL_INLINE_CACHE_SLOTS_H
