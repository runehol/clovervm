#include "jit/dead_code_elimination.h"

#include "jit/block_parameter_join.h"
#include "jit/compilation_storage.h"
#include "jit/graph_rewriter.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <cstddef>
#include <vector>

namespace cl::jit
{
    namespace
    {
        constexpr EffectProfile NonEliminableEffects =
            EffectProfile::MutateExistingObjects | EffectProfile::MayRaise |
            EffectProfile::CallPython | EffectProfile::MayEnterSafepoint |
            EffectProfile::ControlFlow | EffectProfile::TerminateBlock |
            EffectProfile::MachineState;

        bool instruction_can_be_eliminated(const Instruction &instruction)
        {
            return instruction.result_class() != ResultClass::None &&
                   !has_any_effects(
                       instruction_kind_metadata(instruction.kind())
                           .may_effects,
                       NonEliminableEffects);
        }

        class DeadCodeRewrite
        {
        public:
            DeadCodeRewrite(const ControlFlowGraph &graph,
                            const absl::flat_hash_set<InstructionId> &live)
                : graph_(&graph), live_(&live)
            {
            }

            BlockParameterRewrite
            block_parameter(RewriteContext &, const GraphQueries &,
                            const BlockParameterJoin &join)
            {
                const Block &block = join.block();
                Instruction parameter = join.parameter();
                return &block == graph_->normal_entry_block() ||
                               live_->contains(parameter.id())
                           ? BlockParameterRewrite::keep()
                           : BlockParameterRewrite::erase();
            }

            RewriteResult rewrite_instruction(RewriteContext &,
                                              const GraphQueries &,
                                              const Block &,
                                              const Instruction &instruction)
            {
                return instruction_can_be_eliminated(instruction) &&
                               !live_->contains(instruction.id())
                           ? RewriteResult::erase()
                           : RewriteResult::keep();
            }

        private:
            const ControlFlowGraph *graph_;
            const absl::flat_hash_set<InstructionId> *live_;
        };
    }  // namespace

    Result<bool, JitCompilationError>
    eliminate_dead_code(CompilationSession &session, ControlFlowGraph &graph)
    {
        absl::flat_hash_map<InstructionId, BlockParameterJoin> block_parameters;
        for(const Block *block: graph.blocks())
        {
            for(BlockParameterJoin join: graph.block_parameter_joins(*block))
            {
                block_parameters.emplace(join.parameter().id(), join);
            }
        }

        absl::flat_hash_set<InstructionId> live;
        std::vector<InstructionId> worklist;
        auto mark_live = [&](InstructionId instruction) {
            if(live.insert(instruction).second)
            {
                worklist.push_back(instruction);
            }
        };
        for(const Block *block: graph.blocks())
        {
            for(Instruction instruction: block->instructions())
            {
                if(!instruction_can_be_eliminated(instruction))
                {
                    mark_live(instruction.id());
                }
            }
        }

        while(!worklist.empty())
        {
            InstructionId instruction_id = worklist.back();
            worklist.pop_back();

            auto parameter = block_parameters.find(instruction_id);
            if(parameter != block_parameters.end())
            {
                for(IncomingArgument incoming:
                    parameter->second.incoming_arguments())
                {
                    mark_live(incoming.value.instruction_id());
                }
                continue;
            }

            Instruction instruction =
                graph.storage()->instruction(instruction_id);
            visit_operand_references(
                instruction,
                [&](uint32_t, OperandClass, ValueRepresentationRequirement,
                    InstructionId definition) { mark_live(definition); });
        }

        GraphRewriter rewriter(session, graph);
        DeadCodeRewrite rewrite(graph, live);
        RewriteSummary summary =
            rewriter.rewrite_instructions(InstructionTraversal(), rewrite);
        return Result<bool, JitCompilationError>::ok(
            summary.block_parameters_changed || summary.instructions_changed);
    }

}  // namespace cl::jit
