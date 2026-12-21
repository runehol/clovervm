#ifndef CL_JIT_SIDE_EXIT_BINDING_H
#define CL_JIT_SIDE_EXIT_BINDING_H

#include "jit/instruction.h"
#include "jit/side_exit_region_id.h"
#include "jit/transition_program.h"
#include "util/dense_id.h"

#include <absl/container/flat_hash_map.h>

#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    class ControlFlowGraph;

    struct SideExitBinding
    {
        SideExitRegionId region;
        std::vector<TransitionLocation> arguments;

        friend bool operator==(const SideExitBinding &,
                               const SideExitBinding &) = default;

        template <typename H>
        friend H AbslHashValue(H hash, const SideExitBinding &binding)
        {
            return H::combine(std::move(hash), binding.region,
                              binding.arguments);
        }
    };

    using SideExitBindingId = DenseId<SideExitBinding>;

    class SideExitBindings
    {
    public:
        SideExitBindingId binding_for(InstructionId owner) const
        {
            return owners_.at(owner);
        }

        const SideExitBinding &operator[](SideExitBindingId id) const
        {
            return bindings_.at(id.value());
        }

        std::span<const SideExitBinding> bindings() const { return bindings_; }

    private:
        template <typename Assignments>
        friend SideExitBindings
        build_aarch64_side_exit_bindings(const ControlFlowGraph &,
                                         const Assignments &);

        std::vector<SideExitBinding> bindings_;
        absl::flat_hash_map<InstructionId, SideExitBindingId> owners_;
    };

    // Used by the legacy emitter until it consumes the prepared table.
    struct LegacySideExitBinding
    {
        SideExitRegionId region;
        ProgramValueRefRange arguments;
    };

    template <typename InstructionT>
    LegacySideExitBinding
    make_legacy_side_exit_binding(InstructionT instruction)
    {
        return {instruction.side_exit_region(),
                instruction.side_exit_arguments()};
    }

    inline bool operator==(LegacySideExitBinding lhs, LegacySideExitBinding rhs)
    {
        if(lhs.region != rhs.region ||
           lhs.arguments.size() != rhs.arguments.size())
        {
            return false;
        }
        for(size_t index = 0; index < lhs.arguments.size(); ++index)
        {
            if(lhs.arguments[index].instruction_id() !=
               rhs.arguments[index].instruction_id())
            {
                return false;
            }
        }
        return true;
    }

    template <typename H> H AbslHashValue(H hash, LegacySideExitBinding binding)
    {
        H result = H::combine(std::move(hash), binding.region,
                              binding.arguments.size());
        for(size_t index = 0; index < binding.arguments.size(); ++index)
        {
            result = H::combine(std::move(result),
                                binding.arguments[index].instruction_id());
        }
        return result;
    }

}  // namespace cl::jit

#endif  // CL_JIT_SIDE_EXIT_BINDING_H
