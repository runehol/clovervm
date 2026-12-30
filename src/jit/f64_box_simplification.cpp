#include "jit/f64_box_simplification.h"

#include "jit/graph_rewriter.h"
#include "jit/tagged_value_facts.h"
#include "object_model/class_object.h"
#include "runtime/thread_state.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <algorithm>
#include <vector>

namespace cl::jit
{
    namespace
    {
        // Plan complete columns against the original facts. A backedge can
        // supply the BoxF64 even when the initial value is a tagged constant.
        class FloatJoins
        {
        public:
            void plan(const ControlFlowGraph &graph)
            {
                const GraphQueries queries =
                    graph.prepare_queries(GraphQuery::TaggedValueFacts);
                Shape *float_shape =
                    graph.thread_state()
                        .class_for_native_layout(NativeLayoutId::Float)
                        ->get_instance_root_shape();
                for(const Block *block: graph.blocks())
                {
                    if(std::ranges::find(graph.entry_blocks(), block) !=
                       graph.entry_blocks().end())
                        continue;
                    for(const BlockParameterJoin &join:
                        graph.block_parameter_joins(*block))
                    {
                        Instruction parameter = join.parameter();
                        if(parameter.result_class() !=
                               ResultClass::ProgramValue ||
                           parameter.value_representation() !=
                               ValueRepresentation::TaggedValue)
                            continue;
                        bool seeded = false;
                        for(IncomingArgument in: join.incoming_arguments())
                        {
                            Instruction argument = graph.storage()->instruction(
                                in.value.instruction_id());
                            if(argument.kind() == InstructionKind::BoxF64)
                            {
                                // A preheader box alone must not motivate
                                // reboxing a loop invariant on every trip.
                                const BlockEdge *edge =
                                    graph.storage()->block_edge(in.edge);
                                seeded |= edge->source()->loop_depth() >=
                                          block->loop_depth();
                            }
                            else if(queries.tagged_value_facts_of(in.value)
                                        .exact_shape() != float_shape)
                            {
                                seeded = false;
                                break;
                            }
                        }
                        if(!seeded)
                            continue;
                        parameters_.insert(parameter.id());
                        for(IncomingArgument in: join.incoming_arguments())
                        {
                            Instruction argument = graph.storage()->instruction(
                                in.value.instruction_id());
                            if(argument.kind() == InstructionKind::BoxF64)
                                sources_.emplace(
                                    argument.id(),
                                    argument.as<BoxF64Instruction>().source());
                            else
                                pending_[graph.storage()
                                             ->block_edge(in.edge)
                                             ->source()]
                                    .push_back(argument.id());
                        }
                    }
                }
            }

            bool empty() const { return parameters_.empty(); }

            void prepare_sources(CompilationSession &session,
                                 ControlFlowGraph &graph)
            {
                if(pending_.empty())
                    return;
                // An unchecked load is safe here even on a conditional branch.
                // The proof already holds in the predecessor, before either
                // edge.
                GraphRewriter(session, graph)
                    .rewrite_instructions(
                        InstructionTraversal(),
                        [this](RewriteContext &context, const GraphQueries &,
                               const Block &block,
                               const Instruction &instruction) {
                            if(instruction.kind() == InstructionKind::UnboxF64)
                                sources_.emplace(
                                    instruction.as<UnboxF64Instruction>()
                                        .source()
                                        .instruction_id(),
                                    F64Ref(instruction));
                            if(!instruction.is_block_terminator())
                                return RewriteResult::keep();
                            auto it = pending_.find(&block);
                            if(it == pending_.end())
                                return RewriteResult::keep();
                            RewriteResult::InstructionSequence prefix;
                            for(InstructionId id: it->second)
                            {
                                if(sources_.contains(id))
                                    continue;
                                UnboxF64Instruction raw =
                                    context
                                        .make_instruction<UnboxF64Instruction>(
                                            TaggedValueRef(
                                                context.instruction(id)));
                                sources_.emplace(id, F64Ref(raw));
                                prefix.push_back(raw);
                            }
                            if(prefix.empty())
                                return RewriteResult::keep();
                            return RewriteResult::keep_with_prefix(
                                std::move(prefix));
                        });
            }

            BlockParameterRewrite
            block_parameter(RewriteContext &context, const GraphQueries &,
                            const BlockParameterJoin &join)
            {
                if(!parameters_.contains(join.parameter().id()))
                    return BlockParameterRewrite::keep();
                std::vector<IncomingArgumentReplacement> replacements;
                for(IncomingArgument in: join.incoming_arguments())
                    replacements.push_back(
                        {in.edge, sources_.at(in.value.instruction_id())});
                ParameterF64Instruction raw =
                    context.make_instruction<ParameterF64Instruction>();
                BoxF64Instruction box =
                    context.make_instruction<BoxF64Instruction>(F64Ref(raw));
                return BlockParameterRewrite::convert_representation(
                    raw, replacements, RewriteInsertion::insert({box}),
                    ProgramValueRef(box));
            }

        private:
            absl::flat_hash_set<InstructionId> parameters_;
            absl::flat_hash_map<const Block *, std::vector<InstructionId>>
                pending_;
            absl::flat_hash_map<InstructionId, F64Ref> sources_;
        };
    }  // namespace

    Result<bool, JitCompilationError>
    simplify_f64_boxing(CompilationSession &session, ControlFlowGraph &graph)
    {
        FloatJoins joins;
        joins.plan(graph);
        if(!joins.empty())
        {
            joins.prepare_sources(session, graph);
            GraphRewriter(session, graph)
                .rewrite_instructions(InstructionTraversal(), joins);
        }
        GraphRewriter rewriter(session, graph);
        RewriteSummary summary = rewriter.rewrite_instructions(
            InstructionTraversal(),
            [](RewriteContext &context, const GraphQueries &, const Block &,
               const Instruction &instruction) {
                if(instruction.kind() != InstructionKind::UnboxF64)
                {
                    return RewriteResult::keep();
                }
                UnboxF64Instruction unbox =
                    instruction.as<UnboxF64Instruction>();
                Instruction source =
                    context.instruction(unbox.source().instruction_id());
                if(source.kind() != InstructionKind::BoxF64)
                {
                    return RewriteResult::keep();
                }
                return RewriteResult::replace_with_def(
                    source.as<BoxF64Instruction>().source());
            });
        return Result<bool, JitCompilationError>::ok(
            !joins.empty() || summary.instructions_changed);
    }
}  // namespace cl::jit
