#ifndef CL_MANAGED_FRAME_ROOTS_H
#define CL_MANAGED_FRAME_ROOTS_H

#include "bytecode/code_object.h"
#include "memory/heap_reference_slot.h"
#include "runtime/native_stack.h"
#include "runtime/thread_state.h"

#include <cassert>

namespace cl
{
    // Visit one interpreted frame. The walker supplies the bounds for
    // checking the slot ranges and follows the frame link separately.
    template <typename Visitor>
    void visit_interpreted_frame_root_slots(
        Value *fp, [[maybe_unused]] const Value *lower_bound,
        [[maybe_unused]] const Value *upper_bound, Visitor &&visitor)
    {
        Value *code_slot = fp + FrameHeaderCodeObjectOffset;
        CodeObject *code = code_slot->get_ptr<CodeObject>();

        Value *parameter_begin = fp + parameter_register(0);
        Value *parameter_end =
            parameter_begin + code->function_signature.n_parameters;
        assert(parameter_end <= upper_bound);
        for(Value *slot = parameter_begin; slot != parameter_end; ++slot)
        {
            visitor(HeapReferenceSlot(slot));
        }

        Value *ordinary_begin =
            fp - FrameBelowFpSlots - code->n_locals - code->n_temporaries;
        assert(ordinary_begin >= lower_bound);
        for(Value *slot = ordinary_begin; slot != fp - FrameBelowFpSlots;
            ++slot)
        {
            visitor(HeapReferenceSlot(slot));
        }
        visitor(HeapReferenceSlot(fp + FrameHeaderSavedOperandOffset));
        visitor(HeapReferenceSlot(code_slot));
    }

    // Native spills are not tagged slots. Registered native roots and
    // the active accumulator are visited separately by the collector.
    template <typename Visitor>
    void visit_native_stack_root_slots(const NativeStackWalk &walk,
                                       Visitor &&visitor)
    {
        walk.visit_interpreted_frames(
            [&](Value *fp, const Value *lower, const Value *upper) {
                visit_interpreted_frame_root_slots(fp, lower, upper, visitor);
            });
    }
}  // namespace cl

#endif  // CL_MANAGED_FRAME_ROOTS_H
