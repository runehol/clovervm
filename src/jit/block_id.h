#ifndef CL_JIT_BLOCK_ID_H
#define CL_JIT_BLOCK_ID_H

#include "util/dense_id.h"

namespace cl::jit
{
    class Block;

    using BlockId = DenseId<Block>;
}  // namespace cl::jit

#endif  // CL_JIT_BLOCK_ID_H
