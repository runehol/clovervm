#ifndef CL_JIT_CFG_MATERIALIZER_H
#define CL_JIT_CFG_MATERIALIZER_H

#include "jit/block_materializer.h"
#include "jit/graph_builder.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/inlined_vector.h>

#include <span>

namespace cl::jit
{
    struct ScratchPair
    {
        PhysicalRegister saved;
        PhysicalRegister temporary;
    };

    struct MaterializationScratch
    {
        ScratchPair gpr;
        ScratchPair simd;
    };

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
        template <TransferSchedule Schedule> struct AllocatedBlockView
        {
            const Block &block;
            const Schedule &schedule;

            TransferSequence entry() const { return schedule.entry(&block); }
            std::span<const InstructionId> body() const
            {
                return std::span(block.instruction_ids())
                    .first(block.instruction_ids().size() - 1);
            }
            TransferSequence before(InstructionId id) const
            {
                return schedule.before(id);
            }
            InstructionId terminator() const
            {
                return block.instruction_ids().back();
            }
            TransferSequence exit() const { return schedule.exit(&block); }
            auto edges() const
            {
                absl::InlinedVector<AllocatedEdge<const Block *>, 2> result;
                for(auto *edge: block.block_successor_edges())
                {
                    result.push_back({edge->target(), schedule.edge(edge)});
                }
                return result;
            }
        };

        class MaterializedBlockBuilder
        {
            using Arm = LoweredArm<const Block *>;

        public:
            MaterializedBlockBuilder(CompilationSession &session,
                                     const ControlFlowGraph &source,
                                     MaterializationScratch scratch);
            void begin_block(const Block *original)
            {
                current_ = rebuilt_.at(original);
            }
            void emit_original(InstructionId original_instruction_id,
                               const Copies &before);
            void emit_terminal(InstructionId original_instruction_id,
                               const Copies &before)
            {
                emit_original(original_instruction_id, before);
            }
            void
            emit_unconditional_branch(InstructionId original_instruction_id,
                                      const Copies &before, const Arm &edge);
            void emit_conditional_branch(InstructionId original_instruction_id,
                                         const Copies &before,
                                         const Arm &true_edge,
                                         const Arm &false_edge);
            MaterializedCFG finalize();

        private:
            void emit_copies(Block *block, const Copies &copies);
            BlockEdge *make_edge(const Arm &arm);

            GraphBuilder builder_;
            MaterializationScratch scratch_;
            absl::flat_hash_map<const Block *, Block *> rebuilt_;
            InstructionIdOverlay overlay_;
            Block *current_ = nullptr;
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
            output.begin_block(block);
            materialize_block(
                materializer_detail::AllocatedBlockView{*block, schedule},
                output);
        }
        return output.finalize();
    }
}  // namespace cl::jit

#endif  // CL_JIT_CFG_MATERIALIZER_H
