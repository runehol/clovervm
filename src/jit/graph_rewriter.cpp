#include "jit/graph_rewriter.h"

#include "jit/cfg_verifier.h"
#include "jit/instruction_reconstruction.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <cassert>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    ReferenceMapId RewriteContext::emplace_reference_map()
    {
        assert(target_ir_level_ == IRLevel::MachineSSA);
        const ReferenceMapId id = next_reference_map_id(reference_map_count_);
        ++reference_map_count_;
        return id;
    }

    SideExitRegion *RewriteContext::make_side_exit_region(
        std::span<const InstructionId> parameter_ids,
        std::span<const InstructionId> instruction_ids)
    {
        return storage_->make_side_exit_region(parameter_ids, instruction_ids);
    }

    namespace
    {
        void require_rewrite_invariant(bool condition, const char *message)
        {
            if(!condition)
            {
                fatal(message);
            }
        }
    }  // namespace

    std::vector<Block *>
    GraphRewriter::stage_edge_splits(std::span<const EdgeSplitRequest> requests)
    {
        assert(graph_ != nullptr);
        require_rewrite_invariant(graph_->is_published(),
                                  "cannot split an edge in an unpublished CFG");

        absl::flat_hash_set<const BlockEdge *> requested_edges;
        for(const StagedEdgeSplit &split: staged_edge_splits_)
        {
            requested_edges.insert(split.original_edge);
        }

        std::vector<Block *> results;
        results.reserve(requests.size());
        for(const EdgeSplitRequest &request: requests)
        {
            BlockEdge *edge = request.edge;
            require_rewrite_invariant(
                edge != nullptr && graph_->owns_block(edge->source()) &&
                    graph_->owns_block(edge->target()),
                "edge split requires an edge belonging to the rewritten CFG");
            require_rewrite_invariant(
                requested_edges.insert(edge).second,
                "one CFG edge cannot be split more than once");
            require_rewrite_invariant(
                request.placement != EdgeSplitPlacement::BeforeTarget ||
                    edge->target() != graph_->normal_entry_block(),
                "an edge split cannot be placed before the entry block");

            bool owned_by_terminator = false;
            for(BlockEdge *successor: edge->source()->block_successor_edges())
            {
                owned_by_terminator |= successor == edge;
            }
            require_rewrite_invariant(
                owned_by_terminator,
                "edge split requires an executable CFG edge");

            Block *block = storage_->make_block();
            block->graph_ = graph_;
            block->loop_depth_ = edge->source()->loop_depth();

            std::vector<ProgramValueRef> outgoing_arguments;
            outgoing_arguments.reserve(edge->arguments().size());
            for(ProgramValueRef argument: edge->arguments())
            {
                Instruction value =
                    storage_->instruction(argument.instruction_id());
                auto make_parameter = [&]() -> Instruction {
                    switch(value.value_representation())
                    {
                        case ValueRepresentation::TaggedValue:
                            return storage_
                                ->make_instruction<ParameterInstruction>();
                        case ValueRepresentation::F64:
                            return storage_
                                ->make_instruction<ParameterF64Instruction>();
                        case ValueRepresentation::Pointer:
                            return storage_->make_instruction<
                                ParameterPointerInstruction>();
                        case ValueRepresentation::None:
                        case ValueRepresentation::Count:
                            fatal("edge split argument has no value "
                                  "representation");
                    }
                    fatal("invalid edge split argument representation");
                };
                Instruction parameter = make_parameter();
                block->parameter_ids_.push_back(parameter.id());
                outgoing_arguments.emplace_back(parameter);
            }

            BlockEdge *outgoing = storage_->make_block_edge(
                block, edge->target(), outgoing_arguments);
            UnconditionalBranchInstruction terminator =
                storage_->make_instruction<UnconditionalBranchInstruction>(
                    outgoing);
            block->instruction_ids_.push_back(terminator.id());

            staged_edge_splits_.push_back({edge, request.placement, block});
            results.push_back(block);
        }
        return results;
    }

    namespace
    {
        struct DefReplacement
        {
            std::optional<InstructionId> def;
            bool erased;
        };

        using DefReplacements =
            absl::flat_hash_map<InstructionId, DefReplacement>;
        using SequenceReplacements =
            absl::flat_hash_map<InstructionId, InstructionId>;
        using EdgeReplacements =
            absl::flat_hash_map<const BlockEdge *, BlockEdge *>;

        class DefResolver
        {
        public:
            DefResolver(const DefReplacements &def_replacements,
                        const SequenceReplacements &sequence_replacements,
                        const EdgeReplacements &edge_replacements)
                : def_replacements_(&def_replacements),
                  sequence_replacements_(&sequence_replacements),
                  edge_replacements_(&edge_replacements)
            {
            }

            InstructionId resolve(InstructionId def) const
            {
                auto sequence = sequence_replacements_->find(def);
                if(sequence != sequence_replacements_->end())
                {
                    return sequence->second;
                }

                auto replacement = def_replacements_->find(def);
                if(replacement == def_replacements_->end())
                {
                    return def;
                }
                require_rewrite_invariant(
                    !replacement->second.erased,
                    "JIT rewrite uses an erased definition");
                require_rewrite_invariant(
                    replacement->second.def.has_value(),
                    "JIT rewrite resolved a definition to null");
                return *replacement->second.def;
            }

            BlockEdge *resolve(BlockEdge *edge) const
            {
                auto replacement = edge_replacements_->find(edge);
                if(replacement == edge_replacements_->end())
                {
                    return edge;
                }
                return replacement->second;
            }

        private:
            const DefReplacements *def_replacements_;
            const SequenceReplacements *sequence_replacements_;
            const EdgeReplacements *edge_replacements_;
        };

        bool compatible_results(const Instruction &original,
                                const Instruction &replacement)
        {
            if(original.result_class() != replacement.result_class())
            {
                return false;
            }
            return original.result_class() != ResultClass::ProgramValue ||
                   original.value_representation() ==
                       replacement.value_representation();
        }

        bool same_successor_edges(const Instruction &original,
                                  const Instruction &replacement,
                                  const EdgeReplacements &edge_replacements)
        {
            auto original_edges =
                TerminatorInstruction(original).block_successor_edges();
            auto replacement_edges =
                TerminatorInstruction(replacement).block_successor_edges();
            if(original_edges.size() != replacement_edges.size())
            {
                return false;
            }
            for(size_t index = 0; index < original_edges.size(); ++index)
            {
                auto found = edge_replacements.find(original_edges[index]);
                BlockEdge *expected = found == edge_replacements.end()
                                          ? original_edges[index]
                                          : found->second;
                if(replacement_edges[index] != expected)
                {
                    return false;
                }
            }
            return true;
        }

        void validate_available_operands(
            const CompilationStorage &storage, const Instruction &instruction,
            const absl::flat_hash_set<InstructionId> &available_defs)
        {
            visit_operand_references(
                instruction,
                [&](uint32_t, OperandClass operand_class,
                    ValueRepresentationRequirement required_representation,
                    InstructionId definition_id) {
                    Instruction def = storage.instruction(definition_id);
                    require_rewrite_invariant(
                        available_defs.contains(def.id()),
                        "rewritten instruction refers to a definition outside "
                        "its block or before its definition");
                    require_rewrite_invariant(
                        static_cast<uint8_t>(operand_class) ==
                            static_cast<uint8_t>(def.result_class()),
                        "rewritten instruction has an operand with an "
                        "incompatible result class");
                    if(operand_class == OperandClass::ProgramValue)
                    {
                        require_rewrite_invariant(
                            representation_matches(required_representation,
                                                   def.value_representation()),
                            "rewritten instruction has an operand with an "
                            "incompatible value representation");
                    }
                });
        }

        struct StagedBlockRewrite
        {
            Block *block;
            std::vector<InstructionId> parameters;
            std::vector<InstructionId> instructions;
            std::vector<InstructionId> removed_originals;
        };

        struct StagedBlockParameterRewrite
        {
            InstructionId original_parameter;
            BlockParameterRewrite rewrite;
            std::optional<InstructionId> output_parameter;
        };

        using BlockParameterRewrites =
            absl::flat_hash_map<const Block *,
                                std::vector<StagedBlockParameterRewrite>>;
    }  // namespace

    template <bool HasBlockParameterCallback, bool HasBlockEntryCallback,
              bool HasBeforeInstructionCallback, bool HasInstructionCallback>
    RewriteSummary GraphRewriter::rewrite_instructions_erased(
        InstructionTraversal traversal, RewriteInput input, void *callback,
        const ErasedCallbacks &callbacks)
    {
        assert(graph_ != nullptr);
        require_rewrite_invariant(graph_->is_published(),
                                  "cannot rewrite an unpublished JIT CFG");
        assert(traversal.block_order() == BlockOrder::Program);
        require_rewrite_invariant(
            input != RewriteInput::Normalized ||
                !has_graph_query(traversal.queries(), GraphQuery::Uses),
            "normalized rewrite input cannot be combined with use lists");
        require_rewrite_invariant(
            staged_edge_splits_.empty() ||
                traversal.queries() == GraphQuery::None,
            "staged edge splitting cannot be combined with graph queries");
        if constexpr(HasBlockParameterCallback)
        {
            require_rewrite_invariant(
                staged_edge_splits_.empty(),
                "staged edge splitting cannot rewrite block parameters");
        }
        assert(callback != nullptr);
        if constexpr(HasBlockEntryCallback)
        {
            assert(callbacks.at_block_entry != nullptr);
        }
        if constexpr(HasBlockParameterCallback)
        {
            assert(callbacks.block_parameter != nullptr);
        }
        if constexpr(HasBeforeInstructionCallback)
        {
            assert(callbacks.before_instruction != nullptr);
        }
        if constexpr(HasInstructionCallback)
        {
            assert(callbacks.rewrite_instruction != nullptr);
        }

        GraphQueries queries = graph_->prepare_queries(traversal.queries());
        absl::flat_hash_set<InstructionId> allocated_instructions;
        RewriteContext context(session_, storage_, &allocated_instructions,
                               target_ir_level_, graph_->reference_map_count());
        RewriteSummary summary;
        summary.blocks_changed = !staged_edge_splits_.empty();
        summary.ir_level_changed = graph_->ir_level() != target_ir_level_;

        absl::flat_hash_map<const BlockEdge *, Block *> split_block_by_edge;
        absl::flat_hash_map<const Block *, std::vector<Block *>>
            splits_before_block;
        absl::flat_hash_map<const Block *, std::vector<Block *>>
            splits_after_block;
        for(const StagedEdgeSplit &split: staged_edge_splits_)
        {
            split_block_by_edge.emplace(split.original_edge, split.block);
            switch(split.placement)
            {
                case EdgeSplitPlacement::AfterSource:
                    splits_after_block[split.original_edge->source()].push_back(
                        split.block);
                    break;
                case EdgeSplitPlacement::BeforeTarget:
                    splits_before_block[split.original_edge->target()]
                        .push_back(split.block);
                    break;
            }
        }

        std::vector<Block *> rewrite_blocks;
        rewrite_blocks.reserve(graph_->blocks_.size() +
                               staged_edge_splits_.size());
        for(Block *block: graph_->blocks_)
        {
            auto before = splits_before_block.find(block);
            if(before != splits_before_block.end())
            {
                rewrite_blocks.insert(rewrite_blocks.end(),
                                      before->second.begin(),
                                      before->second.end());
            }
            rewrite_blocks.push_back(block);
            auto after = splits_after_block.find(block);
            if(after != splits_after_block.end())
            {
                rewrite_blocks.insert(rewrite_blocks.end(),
                                      after->second.begin(),
                                      after->second.end());
            }
        }

        BlockParameterRewrites block_parameter_rewrites;
        if constexpr(HasBlockParameterCallback)
        {
            block_parameter_rewrites.reserve(rewrite_blocks.size());
            for(const Block *block: rewrite_blocks)
            {
                std::vector<StagedBlockParameterRewrite> rewrites;
                rewrites.reserve(block->parameter_ids_.size());
                for(BlockParameterJoin join:
                    graph_->block_parameter_joins(*block))
                {
                    BlockParameterRewrite rewrite = callbacks.block_parameter(
                        callback, context, queries, join);
                    summary.block_parameters_changed |=
                        rewrite.kind_ != BlockParameterRewrite::Kind::Keep;
                    InstructionId original_parameter = join.parameter().id();
                    std::optional<InstructionId> output_parameter;
                    switch(rewrite.kind_)
                    {
                        case BlockParameterRewrite::Kind::Keep:
                            output_parameter = original_parameter;
                            break;
                        case BlockParameterRewrite::Kind::ConvertRepresentation:
                            assert(
                                rewrite.representation_conversion_.has_value());
                            output_parameter =
                                rewrite.representation_conversion_
                                    ->replacement_parameter;
                            break;
                        case BlockParameterRewrite::Kind::Erase:
                        case BlockParameterRewrite::Kind::ReplaceWithParameter:
                        case BlockParameterRewrite::Kind::
                            MaterializeInDestination:
                            break;
                    }
                    rewrites.push_back({original_parameter, std::move(rewrite),
                                        output_parameter});
                }
                block_parameter_rewrites.emplace(block, std::move(rewrites));
            }

            absl::flat_hash_set<InstructionId> conversion_parameters;
            for(const Block *block: rewrite_blocks)
            {
                const std::vector<StagedBlockParameterRewrite> &rewrites =
                    block_parameter_rewrites.at(block);
                bool has_validated_rewrite = false;
                for(const StagedBlockParameterRewrite &staged: rewrites)
                {
                    switch(staged.rewrite.kind_)
                    {
                        case BlockParameterRewrite::Kind::Keep:
                        case BlockParameterRewrite::Kind::Erase:
                            break;
                        case BlockParameterRewrite::Kind::ReplaceWithParameter:
                        case BlockParameterRewrite::Kind::
                            MaterializeInDestination:
                        case BlockParameterRewrite::Kind::ConvertRepresentation:
                            has_validated_rewrite = true;
                            break;
                    }
                }
                if(!has_validated_rewrite)
                {
                    continue;
                }

                absl::flat_hash_map<InstructionId, size_t> parameter_indices;
                parameter_indices.reserve(block->parameter_ids_.size());
                for(size_t index = 0; index < block->parameter_ids_.size();
                    ++index)
                {
                    parameter_indices.emplace(block->parameter_ids_[index],
                                              index);
                }
                for(size_t index = 0; index < rewrites.size(); ++index)
                {
                    const StagedBlockParameterRewrite &staged = rewrites[index];
                    const BlockParameterRewrite &rewrite = staged.rewrite;
                    require_rewrite_invariant(
                        staged.original_parameter ==
                            block->parameter_ids_[index],
                        "a staged JIT block parameter rewrite changed "
                        "identity");
                    if(rewrite.kind_ ==
                       BlockParameterRewrite::Kind::ConvertRepresentation)
                    {
                        require_rewrite_invariant(
                            rewrite.representation_conversion_.has_value(),
                            "a JIT block parameter representation conversion "
                            "has no description");
                        const BlockParameterRewrite::RepresentationConversion
                            &conversion = *rewrite.representation_conversion_;
                        Instruction original =
                            storage_->instruction(staged.original_parameter);
                        Instruction replacement = storage_->instruction(
                            conversion.replacement_parameter);
                        require_rewrite_invariant(
                            allocated_instructions.contains(replacement.id()),
                            "a JIT block parameter representation conversion "
                            "parameter was not allocated through this "
                            "rewrite's context");
                        require_rewrite_invariant(
                            is_block_parameter_kind(replacement.kind()),
                            "a JIT block parameter representation conversion "
                            "replacement is not a block parameter");
                        require_rewrite_invariant(
                            instruction_kind_is_allowed_at(replacement.kind(),
                                                           target_ir_level_),
                            "a JIT block parameter representation conversion "
                            "replacement is not legal at the target IR level");
                        require_rewrite_invariant(
                            original.result_class() ==
                                replacement.result_class(),
                            "a JIT block parameter representation conversion "
                            "replacement has an incompatible result class");
                        require_rewrite_invariant(
                            original.value_representation() !=
                                replacement.value_representation(),
                            "a JIT block parameter representation conversion "
                            "does not change representation");
                        require_rewrite_invariant(
                            conversion_parameters.insert(replacement.id())
                                .second,
                            "a JIT block parameter representation conversion "
                            "parameter supplies more than one output column");

                        bool is_entry_block = false;
                        for(const Block *entry: graph_->entry_blocks())
                        {
                            is_entry_block |= entry == block;
                        }
                        require_rewrite_invariant(
                            !is_entry_block,
                            "a registered JIT entry block parameter cannot "
                            "change representation");

                        absl::flat_hash_set<BlockEdgeId> expected_edges;
                        expected_edges.reserve(
                            block->predecessor_edges().size());
                        for(const BlockEdge *edge: block->predecessor_edges())
                        {
                            expected_edges.insert(edge->id());
                        }

                        absl::flat_hash_set<BlockEdgeId> supplied_edges;
                        supplied_edges.reserve(conversion.incoming.size());
                        for(const IncomingArgumentReplacement &incoming:
                            conversion.incoming)
                        {
                            require_rewrite_invariant(
                                incoming.edge.value() <
                                    storage_->next_block_edge_id().value(),
                                "a JIT block parameter representation "
                                "conversion names an unknown incoming edge");
                            require_rewrite_invariant(
                                supplied_edges.insert(incoming.edge).second,
                                "a JIT block parameter representation "
                                "conversion names an incoming edge more than "
                                "once");
                            require_rewrite_invariant(
                                expected_edges.contains(incoming.edge),
                                "a JIT block parameter representation "
                                "conversion names a foreign incoming edge");
                            Instruction value = storage_->instruction(
                                incoming.value.instruction_id());
                            require_rewrite_invariant(
                                value.value_representation() ==
                                    replacement.value_representation(),
                                "a JIT block parameter representation "
                                "conversion incoming value has an incompatible "
                                "representation");
                        }
                        require_rewrite_invariant(
                            supplied_edges.size() == expected_edges.size(),
                            "a JIT block parameter representation conversion "
                            "does not replace every incoming edge");

                        require_rewrite_invariant(
                            conversion.destination_materialization
                                .transfer_outputs_.empty(),
                            "a JIT block parameter representation conversion "
                            "materialization may not transfer unrelated "
                            "definitions");
                        size_t result_occurrences = 0;
                        for(Instruction instruction:
                            conversion.destination_materialization
                                .instructions_)
                        {
                            result_occurrences +=
                                instruction.id() ==
                                conversion.materialized_result;
                        }
                        require_rewrite_invariant(
                            result_occurrences == 1,
                            "a JIT block parameter representation conversion "
                            "materialized result must be emitted exactly once");
                        require_rewrite_invariant(
                            compatible_results(
                                original, storage_->instruction(
                                              conversion.materialized_result)),
                            "a JIT block parameter representation conversion "
                            "materialized result is incompatible with the old "
                            "parameter");
                        continue;
                    }
                    if(rewrite.kind_ ==
                       BlockParameterRewrite::Kind::MaterializeInDestination)
                    {
                        require_rewrite_invariant(
                            rewrite.destination_materialization_.has_value(),
                            "a JIT block parameter materialization has no "
                            "description");
                        const BlockParameterRewrite::DestinationMaterialization
                            &materialization =
                                *rewrite.destination_materialization_;
                        require_rewrite_invariant(
                            materialization.insertion.transfer_outputs_.empty(),
                            "a JIT block parameter materialization may not "
                            "transfer unrelated definitions");
                        size_t result_occurrences = 0;
                        for(Instruction instruction:
                            materialization.insertion.instructions_)
                        {
                            result_occurrences +=
                                instruction.id() == materialization.result;
                        }
                        require_rewrite_invariant(
                            result_occurrences == 1,
                            "a JIT block parameter materialization result must "
                            "be emitted exactly once by its insertion");
                        require_rewrite_invariant(
                            compatible_results(
                                storage_->instruction(
                                    staged.original_parameter),
                                storage_->instruction(materialization.result)),
                            "a JIT block parameter materialization has an "
                            "incompatible result");
                        continue;
                    }
                    if(rewrite.kind_ !=
                       BlockParameterRewrite::Kind::ReplaceWithParameter)
                    {
                        continue;
                    }
                    require_rewrite_invariant(
                        rewrite.replacement_.has_value(),
                        "a JIT block parameter replacement has no parameter");
                    auto replacement =
                        parameter_indices.find(*rewrite.replacement_);
                    require_rewrite_invariant(
                        replacement != parameter_indices.end(),
                        "a JIT block parameter replacement is not a parameter "
                        "of the same block");
                    require_rewrite_invariant(
                        rewrites[replacement->second].rewrite.kind_ ==
                            BlockParameterRewrite::Kind::Keep,
                        "a JIT block parameter replacement is not retained");
                    require_rewrite_invariant(
                        compatible_results(
                            storage_->instruction(staged.original_parameter),
                            storage_->instruction(*rewrite.replacement_)),
                        "a JIT block parameter replacement has an "
                        "incompatible result");
                }
            }
        }

        absl::flat_hash_set<InstructionId> staged_instruction_set;
        std::vector<StagedBlockRewrite> staged_blocks;
        staged_blocks.reserve(rewrite_blocks.size());
        bool edges_changed = false;
        auto record_normalization = [&](InstructionId before,
                                        InstructionId after) {
            if(before == after)
            {
                return;
            }
            auto [position, inserted] =
                summary.normalization_remapping.emplace(before, after);
            require_rewrite_invariant(
                inserted || position->second == after,
                "a JIT rewrite instruction has more than one normalized "
                "identity");
        };

        for(Block *block: rewrite_blocks)
        {
            assert(block != nullptr);
            StagedBlockRewrite staged{block, {}, {}, {}};
            staged.parameters.reserve(block->parameter_ids_.size());
            staged.instructions.reserve(block->instruction_ids_.size());
            if constexpr(HasBlockParameterCallback)
            {
                const std::vector<StagedBlockParameterRewrite> &rewrites =
                    block_parameter_rewrites.at(block);
                for(size_t index = 0; index < block->parameter_ids_.size();
                    ++index)
                {
                    InstructionId parameter_id = block->parameter_ids_[index];
                    require_rewrite_invariant(
                        rewrites[index].original_parameter == parameter_id,
                        "a staged JIT block parameter rewrite changed "
                        "identity");
                    if(rewrites[index].output_parameter.has_value())
                    {
                        staged.parameters.push_back(
                            *rewrites[index].output_parameter);
                    }
                    if(!rewrites[index].output_parameter.has_value() ||
                       *rewrites[index].output_parameter != parameter_id)
                    {
                        staged.removed_originals.push_back(parameter_id);
                    }
                }
            }
            else
            {
                staged.parameters = block->parameter_ids_;
            }
            DefReplacements def_replacements;
            EdgeReplacements edge_replacements;
            absl::flat_hash_set<InstructionId> available_defs;
            for(InstructionId parameter: staged.parameters)
            {
                available_defs.insert(parameter);
            }
            if constexpr(HasBlockParameterCallback)
            {
                const std::vector<StagedBlockParameterRewrite> &rewrites =
                    block_parameter_rewrites.at(block);
                for(size_t index = 0; index < rewrites.size(); ++index)
                {
                    const StagedBlockParameterRewrite &staged = rewrites[index];
                    const BlockParameterRewrite &rewrite = staged.rewrite;
                    if(rewrite.kind_ !=
                       BlockParameterRewrite::Kind::ReplaceWithParameter)
                    {
                        continue;
                    }
                    require_rewrite_invariant(
                        staged.original_parameter ==
                            block->parameter_ids_[index],
                        "a staged JIT block parameter rewrite changed "
                        "identity");
                    def_replacements.emplace(
                        staged.original_parameter,
                        DefReplacement{rewrite.replacement_, false});
                    record_normalization(staged.original_parameter,
                                         *rewrite.replacement_);
                }
            }

            auto process_insertion = [&](RewriteInsertion insertion,
                                         const absl::flat_hash_set<
                                             InstructionId>
                                             *allowed_external_defs = nullptr) {
                absl::flat_hash_set<InstructionId> insertion_available_defs =
                    allowed_external_defs == nullptr ? available_defs
                                                     : *allowed_external_defs;
                absl::flat_hash_set<InstructionId> transfer_sources;
                SequenceReplacements no_sequence_replacements;
                DefResolver existing_resolver(def_replacements,
                                              no_sequence_replacements,
                                              edge_replacements);
                for(const RewriteInsertion::TransferOutput &transfer:
                    insertion.transfer_outputs_)
                {
                    require_rewrite_invariant(
                        transfer_sources.insert(transfer.source()).second,
                        "JIT rewrite insertion transfers one source more than "
                        "once");
                    InstructionId active_source =
                        existing_resolver.resolve(transfer.source());
                    require_rewrite_invariant(
                        insertion_available_defs.contains(active_source),
                        "JIT rewrite insertion transfers a source not "
                        "available at the insertion point");
                }

                SequenceReplacements sequence_replacements;
                for(Instruction proposed: insertion.instructions_)
                {
                    require_rewrite_invariant(
                        allocated_instructions.contains(proposed.id()),
                        "inserted instructions must be allocated through this "
                        "rewrite's context");
                    require_rewrite_invariant(
                        !sequence_replacements.contains(proposed.id()),
                        "a rewrite insertion may not emit one instruction "
                        "twice");

                    DefResolver resolver(def_replacements,
                                         sequence_replacements,
                                         edge_replacements);
                    Instruction normalized =
                        rebuild_instruction_with_references(proposed, *storage_,
                                                            resolver, context);
                    require_rewrite_invariant(
                        !normalized.is_poisoned(),
                        "a poisoned instruction cannot be inserted");
                    require_rewrite_invariant(
                        !is_block_parameter_kind(normalized.kind()),
                        "block-parameter instructions cannot be inserted into "
                        "a block body");
                    require_rewrite_invariant(
                        !normalized.is_block_terminator(),
                        "a block terminator cannot be structurally inserted");
                    require_rewrite_invariant(
                        staged_instruction_set.insert(normalized.id()).second,
                        "an instruction cannot occupy more than one graph "
                        "position");
                    sequence_replacements.emplace(proposed.id(),
                                                  normalized.id());
                    record_normalization(proposed.id(), normalized.id());
                    validate_available_operands(*storage_, normalized,
                                                insertion_available_defs);
                    staged.instructions.push_back(normalized.id());
                    if(normalized.result_class() != ResultClass::None)
                    {
                        available_defs.insert(normalized.id());
                        insertion_available_defs.insert(normalized.id());
                        auto [position, inserted] = def_replacements.emplace(
                            proposed.id(),
                            DefReplacement{normalized.id(), false});
                        require_rewrite_invariant(
                            inserted ||
                                (position->second.def == normalized.id() &&
                                 !position->second.erased),
                            "an inserted JIT definition has more than one "
                            "normalized identity");
                    }
                }

                for(const RewriteInsertion::TransferOutput &transfer:
                    insertion.transfer_outputs_)
                {
                    Instruction source =
                        storage_->instruction(transfer.source());
                    auto emitted =
                        sequence_replacements.find(transfer.output());
                    require_rewrite_invariant(
                        emitted != sequence_replacements.end(),
                        "a rewrite insertion transfer output must be emitted "
                        "by that insertion");
                    require_rewrite_invariant(
                        compatible_results(
                            source, storage_->instruction(emitted->second)),
                        "a rewrite insertion transfer has an incompatible "
                        "result class or value representation");
                    def_replacements.insert_or_assign(
                        transfer.source(),
                        DefReplacement{emitted->second, false});
                }

                if(!insertion.instructions_.empty())
                {
                    summary.instructions_changed = true;
                }
            };

            if constexpr(HasBlockParameterCallback)
            {
                const absl::flat_hash_set<InstructionId>
                    destination_materialization_inputs = available_defs;
                const std::vector<StagedBlockParameterRewrite> &rewrites =
                    block_parameter_rewrites.at(block);
                auto materialize_parameter =
                    [&](const StagedBlockParameterRewrite &staged_parameter,
                        RewriteInsertion insertion, InstructionId result,
                        const char *missing_result_message,
                        const char *duplicate_replacement_message) {
                        process_insertion(std::move(insertion),
                                          &destination_materialization_inputs);
                        auto normalized_result = def_replacements.find(result);
                        require_rewrite_invariant(
                            normalized_result != def_replacements.end() &&
                                normalized_result->second.def.has_value() &&
                                !normalized_result->second.erased,
                            missing_result_message);
                        InstructionId replacement =
                            *normalized_result->second.def;
                        bool inserted =
                            def_replacements
                                .emplace(staged_parameter.original_parameter,
                                         DefReplacement{replacement, false})
                                .second;
                        require_rewrite_invariant(
                            inserted, duplicate_replacement_message);
                        record_normalization(
                            staged_parameter.original_parameter, replacement);
                    };
                for(const StagedBlockParameterRewrite &staged_parameter:
                    rewrites)
                {
                    const BlockParameterRewrite &rewrite =
                        staged_parameter.rewrite;
                    if(rewrite.kind_ ==
                       BlockParameterRewrite::Kind::MaterializeInDestination)
                    {
                        const BlockParameterRewrite::DestinationMaterialization
                            &materialization =
                                *rewrite.destination_materialization_;
                        materialize_parameter(
                            staged_parameter, materialization.insertion,
                            materialization.result,
                            "a JIT block parameter materialization result was "
                            "not inserted",
                            "a JIT block parameter materialization has more "
                            "than one replacement");
                        continue;
                    }
                    if(rewrite.kind_ ==
                       BlockParameterRewrite::Kind::ConvertRepresentation)
                    {
                        const BlockParameterRewrite::RepresentationConversion
                            &conversion = *rewrite.representation_conversion_;
                        materialize_parameter(
                            staged_parameter,
                            conversion.destination_materialization,
                            conversion.materialized_result,
                            "a JIT block parameter representation conversion "
                            "materialized result was not inserted",
                            "a JIT block parameter representation conversion "
                            "has more than one replacement");
                    }
                }
            }

            if constexpr(HasBlockEntryCallback)
            {
                process_insertion(callbacks.at_block_entry(callback, context,
                                                           queries, *block));
            }

            for(InstructionId original_id: block->instruction_ids_)
            {
                Instruction original = storage_->instruction(original_id);
                if constexpr(HasBeforeInstructionCallback)
                {
                    process_insertion(callbacks.before_instruction(
                        callback, context, queries, *block, original));
                }
                if(original.is_block_terminator())
                {
                    SequenceReplacements no_sequence_replacements;
                    DefResolver resolver(def_replacements,
                                         no_sequence_replacements,
                                         edge_replacements);
                    for(BlockEdge *edge:
                        TerminatorInstruction(original).block_successor_edges())
                    {
                        std::vector<ProgramValueRef> arguments;
                        arguments.reserve(edge->arguments().size());
                        bool changed = false;
                        const std::vector<StagedBlockParameterRewrite>
                            *parameter_rewrites = nullptr;
                        if constexpr(HasBlockParameterCallback)
                        {
                            parameter_rewrites =
                                &block_parameter_rewrites.at(edge->target());
                            require_rewrite_invariant(
                                parameter_rewrites->size() ==
                                    edge->arguments().size(),
                                "JIT rewrite block parameter count does not "
                                "match incoming edge arguments");
                        }
                        for(size_t index = 0; index < edge->arguments().size();
                            ++index)
                        {
                            if constexpr(HasBlockParameterCallback)
                            {
                                const StagedBlockParameterRewrite
                                    &parameter_rewrite =
                                        (*parameter_rewrites)[index];
                                require_rewrite_invariant(
                                    parameter_rewrite.original_parameter ==
                                        edge->target()->parameter_ids_[index],
                                    "a staged JIT block parameter rewrite "
                                    "changed identity");
                                if(!parameter_rewrite.output_parameter
                                        .has_value())
                                {
                                    changed = true;
                                    continue;
                                }
                            }
                            ProgramValueRef argument = edge->arguments()[index];
                            if constexpr(HasBlockParameterCallback)
                            {
                                const StagedBlockParameterRewrite
                                    &parameter_rewrite =
                                        (*parameter_rewrites)[index];
                                if(parameter_rewrite.rewrite.kind_ ==
                                   BlockParameterRewrite::Kind::
                                       ConvertRepresentation)
                                {
                                    const BlockParameterRewrite::
                                        RepresentationConversion &conversion =
                                            *parameter_rewrite.rewrite
                                                 .representation_conversion_;
                                    bool found_replacement = false;
                                    for(const IncomingArgumentReplacement
                                            &incoming: conversion.incoming)
                                    {
                                        if(incoming.edge == edge->id())
                                        {
                                            argument = incoming.value;
                                            found_replacement = true;
                                            break;
                                        }
                                    }
                                    require_rewrite_invariant(
                                        found_replacement,
                                        "a JIT block parameter representation "
                                        "conversion has no replacement for an "
                                        "incoming edge");
                                    changed = true;
                                }
                                else
                                {
                                    require_rewrite_invariant(
                                        *parameter_rewrite.output_parameter ==
                                            parameter_rewrite
                                                .original_parameter,
                                        "a staged replacement parameter has "
                                        "no replacement edge column");
                                }
                            }
                            InstructionId resolved =
                                resolver.resolve(argument.instruction_id());
                            require_rewrite_invariant(
                                available_defs.contains(resolved),
                                "rewritten block edge refers to a definition "
                                "outside its source block or after the edge");
                            if constexpr(HasBlockParameterCallback)
                            {
                                Instruction output_parameter =
                                    storage_->instruction(
                                        *(*parameter_rewrites)[index]
                                             .output_parameter);
                                require_rewrite_invariant(
                                    storage_->instruction(resolved)
                                            .value_representation() ==
                                        output_parameter.value_representation(),
                                    "rewritten block edge has an argument with "
                                    "an incompatible representation");
                            }
                            changed |= resolved != argument.instruction_id();
                            arguments.emplace_back(
                                storage_->instruction(resolved));
                        }
                        BlockEdge *replacement = edge;
                        auto split = split_block_by_edge.find(edge);
                        if(split != split_block_by_edge.end())
                        {
                            changed = true;
                        }
                        if(changed)
                        {
                            replacement = storage_->make_block_edge(
                                edge->source(),
                                split == split_block_by_edge.end()
                                    ? edge->target()
                                    : split->second,
                                arguments);
                            edges_changed = true;
                        }
                        edge_replacements.emplace(edge, replacement);
                    }
                }

                Instruction callback_input = original;
                if(input == RewriteInput::Normalized)
                {
                    SequenceReplacements no_sequence_replacements;
                    DefResolver resolver(def_replacements,
                                         no_sequence_replacements,
                                         edge_replacements);
                    callback_input = rebuild_instruction_with_references(
                        original, *storage_, resolver, context);
                    record_normalization(original.id(), callback_input.id());
                    validate_available_operands(*storage_, callback_input,
                                                available_defs);
                }
                RewriteResult result = RewriteResult::keep();
                if constexpr(HasInstructionCallback)
                {
                    result = callbacks.rewrite_instruction(
                        callback, context, queries, *block, callback_input);
                }
                SequenceReplacements sequence_replacements;
                RewriteResult::InstructionSequence proposed_instructions;
                std::optional<InstructionId> proposed_replacement;
                bool replacement_is_existing_def = false;
                bool definition_removed = false;

                switch(result.kind_)
                {
                    case RewriteResult::Kind::Keep:
                        proposed_instructions.push_back(callback_input);
                        proposed_replacement =
                            callback_input.result_class() == ResultClass::None
                                ? std::nullopt
                                : std::optional(callback_input.id());
                        break;
                    case RewriteResult::Kind::KeepWithPrefix:
                        proposed_instructions = std::move(result.instructions_);
                        proposed_instructions.push_back(callback_input);
                        proposed_replacement =
                            callback_input.result_class() == ResultClass::None
                                ? std::nullopt
                                : std::optional(callback_input.id());
                        break;
                    case RewriteResult::Kind::KeepWithSuffix:
                        proposed_instructions.push_back(callback_input);
                        proposed_instructions.insert(
                            proposed_instructions.end(),
                            result.instructions_.begin(),
                            result.instructions_.end());
                        proposed_replacement =
                            callback_input.result_class() == ResultClass::None
                                ? std::nullopt
                                : std::optional(callback_input.id());
                        break;
                    case RewriteResult::Kind::Erase:
                        definition_removed = true;
                        break;
                    case RewriteResult::Kind::Replace:
                        proposed_instructions = std::move(result.instructions_);
                        assert(result.replacement_def_.has_value());
                        proposed_replacement = *result.replacement_def_;
                        if(original.result_class() == ResultClass::None)
                        {
                            proposed_replacement = std::nullopt;
                        }
                        break;
                    case RewriteResult::Kind::ReplaceWithoutResult:
                        require_rewrite_invariant(
                            original.result_class() == ResultClass::None,
                            "replace_without_result requires an instruction "
                            "without a result");
                        proposed_instructions = std::move(result.instructions_);
                        break;
                    case RewriteResult::Kind::ReplaceWithDef:
                        require_rewrite_invariant(
                            original.result_class() != ResultClass::None,
                            "replace_with_def requires a result-producing "
                            "instruction");
                        assert(result.instructions_.empty());
                        assert(result.replacement_def_.has_value());
                        proposed_replacement = *result.replacement_def_;
                        replacement_is_existing_def = true;
                        break;
                }

                size_t output_start = staged.instructions.size();
                bool keeps_callback_input =
                    result.kind_ == RewriteResult::Kind::Keep ||
                    result.kind_ == RewriteResult::Kind::KeepWithPrefix ||
                    result.kind_ == RewriteResult::Kind::KeepWithSuffix;
                for(Instruction proposed: proposed_instructions)
                {
                    if(!keeps_callback_input ||
                       proposed.id() != callback_input.id())
                    {
                        require_rewrite_invariant(
                            allocated_instructions.contains(proposed.id()),
                            "replacement instructions must be allocated "
                            "through this rewrite's context");
                    }
                    require_rewrite_invariant(
                        !sequence_replacements.contains(proposed.id()),
                        "a replacement sequence may not emit one instruction "
                        "twice");

                    DefResolver resolver(def_replacements,
                                         sequence_replacements,
                                         edge_replacements);
                    Instruction normalized =
                        rebuild_instruction_with_references(proposed, *storage_,
                                                            resolver, context);
                    require_rewrite_invariant(
                        !normalized.is_poisoned(),
                        "a poisoned instruction cannot be emitted");
                    require_rewrite_invariant(
                        !is_block_parameter_kind(normalized.kind()),
                        "block-parameter instructions cannot be emitted into a "
                        "block body");
                    require_rewrite_invariant(
                        staged_instruction_set.insert(normalized.id()).second,
                        "an instruction cannot occupy more than one graph "
                        "position");
                    sequence_replacements.emplace(proposed.id(),
                                                  normalized.id());
                    record_normalization(proposed.id(), normalized.id());
                    validate_available_operands(*storage_, normalized,
                                                available_defs);
                    staged.instructions.push_back(normalized.id());
                    if(normalized.result_class() != ResultClass::None)
                    {
                        available_defs.insert(normalized.id());
                    }
                }

                std::optional<InstructionId> normalized_replacement;
                if(proposed_replacement.has_value())
                {
                    DefResolver resolver(def_replacements,
                                         sequence_replacements,
                                         edge_replacements);
                    if(replacement_is_existing_def)
                    {
                        normalized_replacement =
                            resolver.resolve(*proposed_replacement);
                        require_rewrite_invariant(
                            available_defs.contains(*normalized_replacement),
                            "replace_with_def requires a definition already "
                            "available in the staged block");
                    }
                    else
                    {
                        auto replacement =
                            sequence_replacements.find(*proposed_replacement);
                        require_rewrite_invariant(
                            replacement != sequence_replacements.end(),
                            "a replacement result must be emitted by its "
                            "replacement sequence");
                        normalized_replacement = replacement->second;
                    }
                    require_rewrite_invariant(
                        compatible_results(
                            original,
                            storage_->instruction(*normalized_replacement)),
                        "a replacement definition has an incompatible result "
                        "class or value representation");
                }

                if(original.result_class() != ResultClass::None)
                {
                    if(definition_removed)
                    {
                        def_replacements.emplace(
                            original.id(), DefReplacement{std::nullopt, true});
                    }
                    else
                    {
                        require_rewrite_invariant(
                            normalized_replacement.has_value(),
                            "a result-producing instruction requires a "
                            "replacement definition");
                        def_replacements.emplace(
                            original.id(),
                            DefReplacement{normalized_replacement, false});
                    }
                }
                else
                {
                    require_rewrite_invariant(
                        !normalized_replacement.has_value(),
                        "an instruction without a result cannot have a "
                        "replacement definition");
                }

                size_t output_count = staged.instructions.size() - output_start;
                bool position_unchanged =
                    output_count == 1 &&
                    staged.instructions[output_start] == original.id();
                bool original_retained = false;
                for(size_t index = output_start;
                    index < staged.instructions.size(); ++index)
                {
                    original_retained |=
                        staged.instructions[index] == original.id();
                }
                if(!original_retained)
                {
                    staged.removed_originals.push_back(original.id());
                }
                if(!position_unchanged)
                {
                    summary.instructions_changed = true;
                }

                bool original_is_terminator = original.is_block_terminator();
                for(size_t index = output_start;
                    index < staged.instructions.size(); ++index)
                {
                    bool is_final_output =
                        index + 1 == staged.instructions.size();
                    bool emitted_terminator =
                        storage_->instruction(staged.instructions[index])
                            .is_block_terminator();
                    if(original_is_terminator)
                    {
                        require_rewrite_invariant(
                            is_final_output || !emitted_terminator,
                            "only the final replacement instruction may be a "
                            "terminator");
                    }
                    else
                    {
                        require_rewrite_invariant(
                            !emitted_terminator,
                            "a non-terminator cannot emit a terminator");
                    }
                }
                if(original_is_terminator)
                {
                    require_rewrite_invariant(output_count != 0,
                                              "a terminator cannot be erased");
                    Instruction new_terminator =
                        storage_->instruction(staged.instructions.back());
                    require_rewrite_invariant(
                        new_terminator.is_block_terminator(),
                        "a terminator replacement must end in a terminator");
                    require_rewrite_invariant(
                        same_successor_edges(original, new_terminator,
                                             edge_replacements),
                        "instruction rewriting cannot change CFG successor "
                        "edges");
                    summary.terminators_changed |=
                        new_terminator.id() != original.id();
                }
            }

            require_rewrite_invariant(!staged.instructions.empty(),
                                      "a rewritten block cannot be empty");
            require_rewrite_invariant(
                storage_->instruction(staged.instructions.back())
                    .is_block_terminator(),
                "a rewritten block must end in a terminator");

            staged_blocks.push_back(std::move(staged));
        }

        if(!summary.block_parameters_changed && !summary.blocks_changed &&
           !summary.instructions_changed && !summary.ir_level_changed)
        {
            return summary;
        }

        // A no-op rewrite discards its staged IDs. A committed rewrite
        // keeps every previous index, including unused entries.
        graph_->reference_maps_.resize(context.reference_map_count_);
        for(StagedBlockRewrite &staged: staged_blocks)
        {
            staged.block->parameter_ids_.swap(staged.parameters);
            staged.block->instruction_ids_.swap(staged.instructions);
        }
        if(summary.blocks_changed)
        {
            graph_->blocks_.swap(rewrite_blocks);
        }
        if(edges_changed)
        {
            graph_->rebuild_predecessor_edge_index();
        }
        for(StagedBlockRewrite &staged: staged_blocks)
        {
            for(InstructionId removed: staged.removed_originals)
            {
                storage_->poison_instruction(removed);
            }
        }
        graph_->ir_level_ = target_ir_level_;
        ++graph_->mutation_generation_;
        staged_edge_splits_.clear();

#ifndef NDEBUG
        CfgVerificationResult verification = verify_cfg(*graph_);
        if(!verification.valid)
        {
            fatal("graph rewriter produced an invalid JIT CFG: " +
                  verification.message);
        }
#endif
        return summary;
    }

#define CL_JIT_INSTANTIATE_GRAPH_REWRITER(parameters, entry, before,           \
                                          instruction)                         \
    template RewriteSummary GraphRewriter::rewrite_instructions_erased<        \
        parameters, entry, before, instruction>(                               \
        InstructionTraversal, RewriteInput, void *, const ErasedCallbacks &);

    CL_JIT_INSTANTIATE_GRAPH_REWRITER(false, false, false, true)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(false, false, true, false)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(false, false, true, true)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(false, true, false, false)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(false, true, false, true)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(false, true, true, false)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(false, true, true, true)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, false, false, false)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, false, false, true)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, false, true, false)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, false, true, true)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, true, false, false)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, true, false, true)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, true, true, false)
    CL_JIT_INSTANTIATE_GRAPH_REWRITER(true, true, true, true)

#undef CL_JIT_INSTANTIATE_GRAPH_REWRITER

}  // namespace cl::jit
