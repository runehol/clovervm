#ifndef CL_OPERATOR_FRAME_H
#define CL_OPERATOR_FRAME_H

#include "object_model/value.h"
#include <cassert>
#include <cstdint>

namespace cl
{
    static ALWAYSINLINE uint32_t
    read_operator_continuation_resume_index(const Value *prefix)
    {
        assert(prefix[0].is_smi());
        int64_t resume_index = prefix[0].get_smi();
        assert(resume_index >= 0 && resume_index <= int64_t(UINT32_MAX));
        return uint32_t(resume_index);
    }

    static ALWAYSINLINE void
    setup_operator_continuation_prefix(Value *prefix, uint32_t resume_index,
                                       Value saved_operand)
    {
        prefix[0] = Value::from_smi(int64_t(resume_index));
        prefix[-1] = saved_operand;
    }

}  // namespace cl

#endif
