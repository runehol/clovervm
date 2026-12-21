#ifndef CL_JIT_CFG_MATERIALIZER_H
#define CL_JIT_CFG_MATERIALIZER_H

#include "jit/graph_builder.h"
#include "jit/physical_register.h"
#include "jit/transfer_resolver.h"

#include <absl/container/flat_hash_map.h>

namespace cl::jit
{
    namespace materializer_detail
    {
        class MaterializedBlockBuilder;
    }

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
                                     MaterializationScratch scratch);

            template <TransferSchedule Schedule>
            void materialize_block(const Block &original,
                                   const Schedule &schedule)
            {
                Block *block = rebuilt_.at(&original);
                TransferSequence entry = schedule.entry(&original);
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

                    const TransferSequence exit = schedule.exit(&original);
                    auto lower_edge = [&](const BlockEdge *edge) {
                        return make_edge(
                            block, *edge,
                            lower_combined(exit, schedule.edge(edge)));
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
            static Copies lower_combined(const TransferSequence &first,
                                         const TransferSequence &second);
            void emit_copies(Block *block, const Copies &copies);
            BlockEdge *make_edge(Block *block, const BlockEdge &original,
                                 const Copies &copies);

            GraphBuilder builder_;
            MaterializationScratch scratch_;
            absl::flat_hash_map<const Block *, Block *> rebuilt_;
            InstructionIdOverlay overlay_;
        };
    }  // namespace materializer_detail

    // Both graphs live in the same session. The schedule is queried only
    // with identities from the published MachineSSA graph.
    template <TransferSchedule Schedule>
    MaterializedCFG
    materialize_cfg(CompilationSession &session, const ControlFlowGraph &source,
                    const Schedule &schedule, MaterializationScratch scratch)
    {
        materializer_detail::MaterializedBlockBuilder output(session, source,
                                                             scratch);
        for(const Block *block: source.blocks())
        {
            output.materialize_block(*block, schedule);
        }
        return output.finalize();
    }
}  // namespace cl::jit

#endif  // CL_JIT_CFG_MATERIALIZER_H
