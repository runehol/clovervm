#include "jit_transfer_verifier.h"

#include "jit/transfer_storage.h"
#include "runtime/fatal.h"

#include <absl/container/inlined_vector.h>

#include <cstddef>

namespace cl::jit
{
    void verify_transfer_sequence(const TransferSequence &first,
                                  const TransferSequence &second)
    {
        struct Binding
        {
            Storage key;
            AllocationType type;
            size_t last_write = 0;
        };

        // Keep every accessed extent, even after its value is overwritten.
        absl::InlinedVector<Binding, 4> bindings;
        auto bind = [&](Storage key, AllocationType type) -> Binding & {
            for(Binding &binding: bindings)
            {
                if(binding.key == key)
                    return binding;
                if(interferes(binding.key, key))
                    fatal("overlapping JIT transfer extents");
            }
            return bindings.emplace_back(Binding{key, type});
        };

        size_t phase_id = 0;
        for(const TransferSequence *part: {&first, &second})
        {
            for(const ParallelTransfer &phase: *part)
            {
                ++phase_id;
                // The first read infers the incoming type. All other reads
                // in this phase must still see the pre-write type.
                for(const Transfer &transfer: phase)
                {
                    const Storage src = storage(transfer.type, transfer.source);
                    if(bind(src, transfer.type).type != transfer.type)
                        fatal("inconsistent JIT transfer read type");
                }
                for(const Transfer &transfer: phase)
                {
                    const Storage dst =
                        storage(transfer.type, transfer.destination);
                    Binding &binding = bind(dst, transfer.type);
                    if(binding.last_write == phase_id)
                        fatal("duplicate JIT transfer destination in parallel "
                              "phase");
                    binding.last_write = phase_id;
                    binding.type = transfer.type;
                }
            }
        }
    }
}  // namespace cl::jit
