#ifndef CL_CODE_OBJECT_STRONG_SLOTS_H
#define CL_CODE_OBJECT_STRONG_SLOTS_H

#include "bytecode/code_object.h"
#include "bytecode/inline_cache_slots.h"
#include "memory/gc_config.h"
#include "runtime/expanded_call.h"

namespace cl
{
    namespace inline_cache_detail
    {
        template <typename Visitor> struct StrongCacheSlots
        {
            Visitor &visitor;

            template <typename T> void target(T *&ptr)
            {
                if(ptr)
                    visitor(HeapReferenceSlot(&ptr));
            }

            void value(Value &value)
            {
                if(value.is_ptr())
                    visitor(HeapReferenceSlot(&value));
            }

            void key(ShapeKey &key) { key.visit_strong_slot(visitor); }
        };
    }  // namespace inline_cache_detail

    template <typename Visitor>
    void InlineCacheTables::visit_strong_slots(Visitor &&visitor)
    {
        inline_cache_detail::StrongCacheSlots<Visitor> slots{visitor};
        inline_cache_detail::visit_entries(*this, [&](auto &cache) {
            inline_cache_detail::visit_fields(cache, slots);
        });
    }

    template <typename Visitor>
    void CodeObject::visit_custom_strong_slots(Visitor &&visitor)
    {
        visitor(HeapReferenceSlot(&shape));
        visitor(HeapReferenceSlot(&overflow_storage));
        visitor(HeapReferenceSlot(&defining_module));
        visitor(HeapReferenceSlot(&local_scope));
        visitor(HeapReferenceSlot(&name));
        visitor(HeapReferenceSlot(&lexical_qualname));
        visitor(HeapReferenceSlot(&docstring));
        visitor(HeapReferenceSlot(&jit_code));
        function_keyword_remap.keyword_bindable_names
            .visit_strong_reference_slots(visitor);
        function_keyword_remap.keyword_bindable_parameter_indexes
            .visit_strong_reference_slots(visitor);
        for(Owned<Value> &constant: constant_table)
        {
            visitor(HeapReferenceSlot(&constant));
        }
        if constexpr(UseTracingGC)
            inline_caches.visit_strong_slots(visitor);

        // Expanded-call plans own their keyword names in both builds.
        for(ExpandedCallInlineCache &cache: inline_caches.expanded_call_caches)
        {
            if(cache.binding_plan != nullptr)
            {
                for(Owned<TValue<String>> &name:
                    cache.binding_plan->keyword_names)
                {
                    visitor(HeapReferenceSlot(&name));
                }
            }
        }
    }
}  // namespace cl

#endif  // CL_CODE_OBJECT_STRONG_SLOTS_H
