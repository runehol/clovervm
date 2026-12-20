#ifndef CL_JIT_BLOCK_MATERIALIZER_H
#define CL_JIT_BLOCK_MATERIALIZER_H

#include "jit/transfer_resolver.h"

#include <cassert>

namespace cl::jit
{
    template <typename Target> struct AllocatedEdge
    {
        Target original_target;
        TransferSequence transfers;
    };

    template <typename Target> struct LoweredArm
    {
        Target original_target;
        Copies copies;

        bool needs_helper() const { return !copies.empty(); }
    };

    namespace materializer_detail
    {
        // No original instruction separates these phases. Compose them
        // together so cancellation and load reuse can cross the boundary.
        inline Copies lower_combined(const TransferSequence &first,
                                     const TransferSequence &second)
        {
            if(first.empty())
            {
                return lower_transfers(second);
            }
            if(second.empty())
            {
                return lower_transfers(first);
            }
            auto combined = first;
            combined.insert(combined.end(), second.begin(), second.end());
            return lower_transfers(combined);
        }

        template <typename Target>
        LoweredArm<Target> lower_arm(const TransferSequence &exit,
                                     const AllocatedEdge<Target> &edge)
        {
            return {edge.original_target, lower_combined(exit, edge.transfers)};
        }
    }  // namespace materializer_detail

    // Input exposes the original body separately from its terminator.
    // Output consumes each position synchronously, in original arm order.
    template <typename Input, typename Output>
    void materialize_block(const Input &in, Output &out)
    {
        auto entry = in.entry();
        for(auto id: in.body())
        {
            out.emit_original(
                id, materializer_detail::lower_combined(entry, in.before(id)));
            entry.clear();
        }

        // In a terminator-only block the entry phases still apply here.
        auto id = in.terminator();
        auto before = materializer_detail::lower_combined(entry, in.before(id));
        auto edges = in.edges();
        if(edges.empty())
        {
            out.emit_terminal(id, before);
            return;
        }

        auto exit = in.exit();
        auto first = materializer_detail::lower_arm(exit, edges[0]);
        if(edges.size() == 1)
        {
            out.emit_unconditional_branch(id, before, first);
            return;
        }

        assert(edges.size() == 2);
        auto second = materializer_detail::lower_arm(exit, edges[1]);
        out.emit_conditional_branch(id, before, first, second);
    }
}  // namespace cl::jit

#endif  // CL_JIT_BLOCK_MATERIALIZER_H
