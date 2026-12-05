#ifndef CL_MANAGED_FRAME_ROOTS_H
#define CL_MANAGED_FRAME_ROOTS_H

#include "bytecode/code_object.h"
#include "memory/heap_reference_slot.h"
#include "runtime/thread_state.h"

#include <cassert>

namespace cl
{
    // The record describes this thread's current committed frame or an idle
    // stack. Frame layout and links stay valid throughout the visit. Visit
    // the record's accumulator and active code separately.
    template <typename Visitor>
    void visit_managed_frame_root_slots(const ThreadState &thread,
                                        const PublishedFrameState &record,
                                        Visitor &&visitor)
    {
        Value *fp = record.frame_pointer;
        Value code_value = record.active_code_object_or_not_present;
        Value *sentinel = thread.clover_frame_sentinel();
        assert(sentinel < thread.clover_stack_end());
        assert(fp != nullptr);
        while(fp != sentinel)
        {
            assert(fp >= thread.clover_stack_begin() && fp < sentinel);
            CodeObject *code = code_value.get_ptr<CodeObject>();
            Value *caller_fp = decode_frame_payload_ptr<Value *>(
                fp[FrameHeaderPreviousFpOffset]);
            assert(caller_fp > fp && caller_fp <= sentinel);

            Value *parameter_end =
                fp + FrameHeaderSize + code->get_padded_n_parameters();
            assert(parameter_end <= caller_fp);
            Value *parameter_begin =
                parameter_end - code->function_signature.n_parameters;
            for(Value *slot = parameter_begin; slot != parameter_end; ++slot)
            {
                visitor(HeapReferenceSlot(slot));
            }

            Value *ordinary_begin = fp - code->n_locals - code->n_temporaries;
            assert(ordinary_begin >= thread.clover_stack_begin());
            for(Value *slot = ordinary_begin; slot != fp; ++slot)
            {
                visitor(HeapReferenceSlot(slot));
            }
            if(code->has_continuation_slots())
            {
                Value *saved_value = code->interpreter_frame_low(fp);
                assert(saved_value >= thread.clover_stack_begin());
                visitor(HeapReferenceSlot(saved_value));
            }

            Value *caller_code = fp + FrameHeaderReturnCodeObjectOffset;
            visitor(HeapReferenceSlot(caller_code));
            code_value = *caller_code;
            fp = caller_fp;
        }
    }
}  // namespace cl

#endif  // CL_MANAGED_FRAME_ROOTS_H
