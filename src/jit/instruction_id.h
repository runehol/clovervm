#ifndef CL_JIT_INSTRUCTION_ID_H
#define CL_JIT_INSTRUCTION_ID_H

#include "util/dense_id.h"

namespace cl::jit
{
    class Instruction;
    using InstructionId = DenseId<Instruction>;
}  // namespace cl::jit

#endif  // CL_JIT_INSTRUCTION_ID_H
