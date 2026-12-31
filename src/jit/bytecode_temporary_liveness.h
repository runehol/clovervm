#ifndef CL_JIT_BYTECODE_TEMPORARY_LIVENESS_H
#define CL_JIT_BYTECODE_TEMPORARY_LIVENESS_H

#include "bytecode/bytecode_decoder.h"
#include "jit/bytecode_state.h"
#include "util/bit_set_vector.h"

#include <cassert>
#include <cstdint>

namespace cl::jit
{
    class BytecodeTemporaryLiveness
    {
    public:
        BytecodeTemporaryLiveness(const CodeObject &code_object,
                                  const BytecodeDecoder &decoder);

        // Prepare a block from the same decoder. Queries use block-relative
        // instruction indices and temporary indices starting after the locals.
        void prepare_block(const BytecodeBlock &block);
        bool live_before(uint32_t instruction_index,
                         uint32_t temporary_index) const
        {
            assert(instruction_index < prepared_instruction_count_);
            return live_before_.test(instruction_index, temporary_index);
        }

    private:
        void union_successors(const BytecodeBlock &block, BitSetView live);

        BitSetVector live_in_;
        BitSetVector live_before_;
        BitSetVector scratch_;
        BytecodeStateOrder order_;
        uint32_t prepared_instruction_count_ = 0;
    };
}  // namespace cl::jit

#endif  // CL_JIT_BYTECODE_TEMPORARY_LIVENESS_H
