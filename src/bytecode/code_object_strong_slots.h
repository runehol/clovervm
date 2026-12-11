#ifndef CL_CODE_OBJECT_STRONG_SLOTS_H
#define CL_CODE_OBJECT_STRONG_SLOTS_H

#include "bytecode/code_object.h"
#include "runtime/expanded_call.h"

namespace cl
{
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
        // Cache guards and resolved targets are weak. Only the cached binding
        // plan's explicitly owned keyword names contribute strong slots here.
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
