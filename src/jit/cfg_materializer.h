#ifndef CL_JIT_CFG_MATERIALIZER_H
#define CL_JIT_CFG_MATERIALIZER_H

#include "jit/frame_layout.h"
#include "jit/graph_builder.h"
#include "jit/materializer_resolver.h"
#include "jit/physical_register.h"
#include "jit/reference_map.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>

#include <cassert>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace materializer_detail
    {
        class MaterializedBlockBuilder;
    }  // namespace materializer_detail

    class InstructionIdOverlay
    {
    public:
        InstructionId original_id(InstructionId id) const
        {
            auto it = originals_.find(id);
            return it == originals_.end() ? id : it->second;
        }

    private:
        friend class materializer_detail::MaterializedBlockBuilder;
        absl::flat_hash_map<InstructionId, InstructionId> originals_;
    };

    struct MaterializedCFG
    {
        ControlFlowGraph *graph;
        InstructionIdOverlay overlay;
    };

    namespace materializer_detail
    {
        class MaterializedBlockBuilder
        {
        public:
            MaterializedBlockBuilder(CompilationSession &session,
                                     const ControlFlowGraph &source,
                                     MaterializationScratch scratch,
                                     FrameLayout frame_layout,
                                     std::vector<ReferenceMap> reference_maps);

            template <TransferSchedule Schedule>
            void materialize_block(const Block &original,
                                   const Schedule &schedule)
            {
                Block *block = rebuilt_.at(&original);
                TransferSequence entry = schedule.entry(original.id());
                for(Instruction instruction: original.instructions())
                {
                    // The first instruction can itself be the terminator.
                    emit_copies(block,
                                lower_combined(
                                    entry, schedule.before(instruction.id())));
                    entry.clear();
                    const InstructionKind kind = instruction.kind();
                    if(kind != InstructionKind::UnconditionalBranch &&
                       kind != InstructionKind::ConditionalBranch)
                    {
                        builder_.append_instruction(block, instruction);
                        continue;
                    }

                    const TransferSequence exit = schedule.exit(original.id());
                    auto lower_edge = [&](const BlockEdge *edge) {
                        return make_edge(
                            block, *edge,
                            lower_combined(exit, schedule.edge(edge->id())));
                    };
                    if(kind == InstructionKind::UnconditionalBranch)
                    {
                        auto branch =
                            instruction.as<UnconditionalBranchInstruction>();
                        auto rebuilt = builder_.emplace_instruction<
                            UnconditionalBranchInstruction>(
                            block, lower_edge(branch.edge()));
                        overlay_.originals_.emplace(rebuilt.id(),
                                                    instruction.id());
                    }
                    else
                    {
                        auto branch =
                            instruction.as<ConditionalBranchInstruction>();
                        // Helper order must be independent of argument
                        // evaluation order.
                        BlockEdge *taken = lower_edge(branch.true_edge());
                        BlockEdge *other = lower_edge(branch.false_edge());
                        auto rebuilt = builder_.emplace_instruction<
                            ConditionalBranchInstruction>(
                            block, branch.condition(), taken, other);
                        overlay_.originals_.emplace(rebuilt.id(),
                                                    instruction.id());
                    }
                }
            }

            MaterializedCFG finalize();

        private:
            static void verify_machine_widths(const TransferSequence &sequence)
            {
                for(const ParallelTransfer &phase: sequence)
                {
                    for(const Transfer &transfer: phase)
                    {
                        if(byte_width(transfer.type) != 8)
                            fatal("unsupported Machine copy width");
                    }
                }
            }

            // No original instruction separates these phases. Compose
            // across the boundary before resolving either part.
            static materializer::Copies
            lower_combined(const TransferSequence &first,
                           const TransferSequence &second)
            {
                // Composition can erase even a whole unsupported phase.
                verify_machine_widths(first);
                verify_machine_widths(second);
                if(first.empty())
                    return materializer::lower_transfers(second);
                if(second.empty())
                    return materializer::lower_transfers(first);
                TransferSequence combined = first;
                combined.insert(combined.end(), second.begin(), second.end());
                return materializer::lower_transfers(combined);
            }

            void emit_copies(Block *block, const materializer::Copies &copies);

            BlockEdge *make_edge(Block *block, const BlockEdge &original,
                                 const materializer::Copies &copies)
            {
                Block *target = rebuilt_.at(original.target());
                if(!copies.empty())
                {
                    Block *helper = builder_.emplace_block();
                    builder_.set_loop_depth(helper, block->loop_depth());
                    emit_copies(helper, copies);
                    builder_
                        .emplace_instruction<UnconditionalBranchInstruction>(
                            helper, builder_.make_block_edge(helper, target));
                    target = helper;
                }
                // The arguments name uses in the source, even when a helper
                // performs the transfer. The helper itself has no SSA
                // arguments.
                return builder_.make_block_edge(block, target,
                                                original.arguments());
            }

            GraphBuilder builder_;
            MaterializationScratch scratch_;
            FrameLayout frame_layout_;
            absl::flat_hash_map<const Block *, Block *> rebuilt_;
            InstructionIdOverlay overlay_;
        };
    }  // namespace materializer_detail

    // Both graphs live in the same session. The schedule is queried only
    // with identities from the published MachineSSA graph. The completed
    // map array retains all source indices, including unused entries.
    template <TransferSchedule Schedule>
    MaterializedCFG
    materialize_cfg(CompilationSession &session, const ControlFlowGraph &source,
                    const Schedule &schedule, MaterializationScratch scratch,
                    FrameLayout frame_layout,
                    std::vector<ReferenceMap> reference_maps)
    {
        assert(reference_maps.size() == source.reference_map_count());
        materializer_detail::MaterializedBlockBuilder output(
            session, source, scratch, frame_layout, std::move(reference_maps));
        for(const Block *block: source.blocks())
        {
            output.materialize_block(*block, schedule);
        }
        return output.finalize();
    }
}  // namespace cl::jit

#endif  // CL_JIT_CFG_MATERIALIZER_H
