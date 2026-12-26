#ifndef CL_TESTS_JIT_TRANSFER_VERIFIER_H
#define CL_TESTS_JIT_TRANSFER_VERIFIER_H

#include "jit/transfer_schedule.h"

namespace cl::jit
{
    // Check the storage and type preconditions for one uninterrupted
    // position, including the boundary between its two schedule points.
    void verify_transfer_sequence(const TransferSequence &first,
                                  const TransferSequence &second);
}  // namespace cl::jit

#endif  // CL_TESTS_JIT_TRANSFER_VERIFIER_H
