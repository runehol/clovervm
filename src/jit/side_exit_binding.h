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
    class EffectiveAssignments;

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
        friend SideExitBindings
        build_aarch64_side_exit_bindings(const ControlFlowGraph &,
                                         const EffectiveAssignments &, int32_t);

        std::vector<SideExitBinding> bindings_;
        absl::flat_hash_map<InstructionId, SideExitBindingId> owners_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_SIDE_EXIT_BINDING_H
