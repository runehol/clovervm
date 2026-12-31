#ifndef CL_JIT_GRAPH_REWRITER_H
#define CL_JIT_GRAPH_REWRITER_H

#include "jit/block_parameter_join.h"
#include "jit/compilation_session.h"
#include "jit/graph_queries.h"
#include "jit/instruction_traversal.h"
#include "jit/reference_map.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>
#include <absl/container/inlined_vector.h>

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace cl::jit
{
    class SideExitRegion;

    enum class RewriteInput : uint8_t
    {
        Original,
        Normalized,
    };

    class RewriteContext
    {
    public:
        // All callbacks in a rewrite must share one sequence of staged IDs.
        RewriteContext(const RewriteContext &) = delete;
        RewriteContext &operator=(const RewriteContext &) = delete;

        ReferenceMapId emplace_reference_map();

        template <typename T, typename... Args>
        T make_instruction(Args &&...args)
        {
            T instruction =
                storage_->make_instruction<T>(std::forward<Args>(args)...);
            allocated_instructions_->insert(instruction.id());
            return instruction;
        }

        template <typename T> T retain_and_pin_value(T value)
        {
            return session_->retain_and_pin_value(value);
        }

        Instruction instruction(InstructionId id) const
        {
            return storage_->instruction(id);
        }

        SideExitRegion *
        make_side_exit_region(std::span<const InstructionId> parameter_ids,
                              std::span<const InstructionId> instruction_ids);

    private:
        friend class GraphRewriter;

        RewriteContext(
            CompilationSession *session, CompilationStorage *storage,
            absl::flat_hash_set<InstructionId> *allocated_instructions,
            IRLevel target_ir_level, size_t reference_map_count)
            : session_(session), storage_(storage),
              allocated_instructions_(allocated_instructions),
              target_ir_level_(target_ir_level),
              reference_map_count_(reference_map_count)
        {
        }

        CompilationSession *session_;
        CompilationStorage *storage_;
        absl::flat_hash_set<InstructionId> *allocated_instructions_;
        [[maybe_unused]] IRLevel target_ir_level_;
        size_t reference_map_count_;
    };

    class RewriteInsertion
    {
    public:
        using InstructionSequence = absl::InlinedVector<Instruction, 2>;

        class TransferOutput
        {
        public:
            TransferOutput(ProgramValueRef source, ProgramValueRef output)
                : source_(source.instruction_id()),
                  output_(output.instruction_id())
            {
            }

            TransferOutput(SnapshotRef source, SnapshotRef output)
                : source_(source.instruction_id()),
                  output_(output.instruction_id())
            {
            }

            InstructionId source() const { return source_; }
            InstructionId output() const { return output_; }

        private:
            InstructionId source_;
            InstructionId output_;
        };

        using TransferOutputs = absl::InlinedVector<TransferOutput, 2>;

        static RewriteInsertion none() { return RewriteInsertion(); }

        static RewriteInsertion insert(InstructionSequence instructions)
        {
            return RewriteInsertion(std::move(instructions), {});
        }

        static RewriteInsertion
        insert_transfers(InstructionSequence instructions,
                         TransferOutputs outputs)
        {
            return RewriteInsertion(std::move(instructions),
                                    std::move(outputs));
        }

    private:
        friend class GraphRewriter;

        RewriteInsertion() = default;

        RewriteInsertion(InstructionSequence instructions,
                         TransferOutputs outputs)
            : instructions_(std::move(instructions)),
              transfer_outputs_(std::move(outputs))
        {
        }

        InstructionSequence instructions_;
        TransferOutputs transfer_outputs_;
    };

    struct IncomingArgumentReplacement
    {
        BlockEdgeId edge;
        ProgramValueRef value;
    };

    class BlockParameterRewrite
    {
    public:
        static BlockParameterRewrite keep()
        {
            return BlockParameterRewrite(Kind::Keep);
        }

        static BlockParameterRewrite erase()
        {
            return BlockParameterRewrite(Kind::Erase);
        }

        static BlockParameterRewrite
        replace_with_destination_parameter(ProgramValueRef parameter)
        {
            return BlockParameterRewrite(Kind::ReplaceWithParameter,
                                         parameter.instruction_id());
        }

        static BlockParameterRewrite
        materialize_in_destination(RewriteInsertion insertion,
                                   ProgramValueRef result)
        {
            return BlockParameterRewrite(DestinationMaterialization{
                std::move(insertion), result.instruction_id()});
        }

        static BlockParameterRewrite convert_representation(
            Instruction replacement_parameter,
            std::span<const IncomingArgumentReplacement> incoming,
            RewriteInsertion destination_materialization,
            ProgramValueRef materialized_result)
        {
            return BlockParameterRewrite(RepresentationConversion{
                replacement_parameter.id(),
                std::vector<IncomingArgumentReplacement>(incoming.begin(),
                                                         incoming.end()),
                std::move(destination_materialization),
                materialized_result.instruction_id()});
        }

    private:
        friend class GraphRewriter;

        struct DestinationMaterialization
        {
            RewriteInsertion insertion;
            InstructionId result;
        };

        struct RepresentationConversion
        {
            InstructionId replacement_parameter;
            std::vector<IncomingArgumentReplacement> incoming;
            RewriteInsertion destination_materialization;
            InstructionId materialized_result;
        };

        enum class Kind : uint8_t
        {
            Keep,
            Erase,
            ReplaceWithParameter,
            MaterializeInDestination,
            ConvertRepresentation,
        };

        explicit BlockParameterRewrite(
            Kind kind, std::optional<InstructionId> replacement = std::nullopt)
            : kind_(kind), replacement_(replacement)
        {
        }

        explicit BlockParameterRewrite(
            DestinationMaterialization materialization)
            : kind_(Kind::MaterializeInDestination),
              destination_materialization_(std::move(materialization))
        {
        }

        explicit BlockParameterRewrite(RepresentationConversion conversion)
            : kind_(Kind::ConvertRepresentation),
              representation_conversion_(std::move(conversion))
        {
        }

        Kind kind_;
        std::optional<InstructionId> replacement_;
        std::optional<DestinationMaterialization> destination_materialization_;
        std::optional<RepresentationConversion> representation_conversion_;
    };

    class RewriteResult
    {
    public:
        using InstructionSequence = absl::InlinedVector<Instruction, 2>;

        static RewriteResult keep() { return RewriteResult(Kind::Keep); }

        static RewriteResult erase() { return RewriteResult(Kind::Erase); }

        static RewriteResult keep_with_prefix(InstructionSequence instructions)
        {
            return RewriteResult(Kind::KeepWithPrefix, std::move(instructions));
        }

        static RewriteResult keep_with_suffix(InstructionSequence instructions)
        {
            return RewriteResult(Kind::KeepWithSuffix, std::move(instructions));
        }

        static RewriteResult replace(Instruction instruction)
        {
            return RewriteResult(Kind::Replace, {instruction},
                                 instruction.id());
        }

        static RewriteResult replace(InstructionSequence instructions,
                                     ProgramValueRef result)
        {
            return RewriteResult(Kind::Replace, std::move(instructions),
                                 result.instruction_id());
        }

        static RewriteResult replace(InstructionSequence instructions,
                                     SnapshotRef result)
        {
            return RewriteResult(Kind::Replace, std::move(instructions),
                                 result.instruction_id());
        }

        static RewriteResult
        replace_without_result(InstructionSequence instructions)
        {
            return RewriteResult(Kind::ReplaceWithoutResult,
                                 std::move(instructions));
        }

        static RewriteResult replace_with_def(ProgramValueRef def)
        {
            return RewriteResult(Kind::ReplaceWithDef, {},
                                 def.instruction_id());
        }

        static RewriteResult replace_with_def(SnapshotRef def)
        {
            return RewriteResult(Kind::ReplaceWithDef, {},
                                 def.instruction_id());
        }

    private:
        friend class GraphRewriter;

        enum class Kind : uint8_t
        {
            Keep,
            KeepWithPrefix,
            KeepWithSuffix,
            Erase,
            Replace,
            ReplaceWithoutResult,
            ReplaceWithDef,
        };

        RewriteResult(
            Kind kind, InstructionSequence instructions = {},
            std::optional<InstructionId> replacement_def = std::nullopt)
            : kind_(kind), instructions_(std::move(instructions)),
              replacement_def_(replacement_def)
        {
        }

        Kind kind_;
        InstructionSequence instructions_;
        std::optional<InstructionId> replacement_def_;
    };

    using NormalizationRemapping =
        absl::flat_hash_map<InstructionId, InstructionId>;

    struct RewriteSummary
    {
        bool block_parameters_changed = false;
        bool blocks_changed = false;
        bool instructions_changed = false;
        bool terminators_changed = false;
        bool ir_level_changed = false;
        NormalizationRemapping normalization_remapping;
    };

    enum class EdgeSplitPlacement : uint8_t
    {
        AfterSource,
        BeforeTarget,
    };

    struct EdgeSplitRequest
    {
        BlockEdge *edge;
        EdgeSplitPlacement placement;
    };

    class GraphRewriter
    {
    public:
        GraphRewriter(CompilationSession &session, ControlFlowGraph &graph)
            : session_(&session), storage_(session.storage()), graph_(&graph),
              target_ir_level_(graph.ir_level())
        {
            assert(graph_->storage() == storage_);
        }

        void set_target_ir_level(IRLevel target) { target_ir_level_ = target; }

        std::vector<Block *>
        stage_edge_splits(std::span<const EdgeSplitRequest> requests);

        template <typename Callback>
        RewriteSummary rewrite_instructions(InstructionTraversal traversal,
                                            Callback &&callback)
        {
            return rewrite_instructions(traversal, RewriteInput::Original,
                                        std::forward<Callback>(callback));
        }

        template <typename Callback>
        RewriteSummary rewrite_instructions(InstructionTraversal traversal,
                                            RewriteInput input,
                                            Callback &&callback)
        {
            using CallbackType = std::remove_reference_t<Callback>;
            constexpr bool IsInstructionCallback =
                std::is_invocable_r_v<RewriteResult, CallbackType &,
                                      RewriteContext &, const GraphQueries &,
                                      const Block &, const Instruction &>;
            constexpr bool HasBlockEntryCallback =
                requires(CallbackType &candidate, RewriteContext &context,
                         const GraphQueries &queries, const Block &block) {
                    {
                        candidate.at_block_entry(context, queries, block)
                    } -> std::same_as<RewriteInsertion>;
                };
            constexpr bool HasBlockParameterCallback = requires(
                CallbackType &candidate, RewriteContext &context,
                const GraphQueries &queries, const BlockParameterJoin &join) {
                {
                    candidate.block_parameter(context, queries, join)
                } -> std::same_as<BlockParameterRewrite>;
            };
            constexpr bool HasBeforeInstructionCallback =
                requires(CallbackType &candidate, RewriteContext &context,
                         const GraphQueries &queries, const Block &block,
                         const Instruction &instruction) {
                    {
                        candidate.before_instruction(context, queries, block,
                                                     instruction)
                    } -> std::same_as<RewriteInsertion>;
                };
            constexpr bool HasInstructionMethod =
                requires(CallbackType &candidate, RewriteContext &context,
                         const GraphQueries &queries, const Block &block,
                         const Instruction &instruction) {
                    {
                        candidate.rewrite_instruction(context, queries, block,
                                                      instruction)
                    } -> std::same_as<RewriteResult>;
                };

            static_assert(
                IsInstructionCallback || HasBlockParameterCallback ||
                    HasBlockEntryCallback || HasBeforeInstructionCallback ||
                    HasInstructionMethod,
                "a JIT rewrite callback has no supported callback operation");
            static_assert(
                !IsInstructionCallback ||
                    (!HasBlockParameterCallback && !HasBlockEntryCallback &&
                     !HasBeforeInstructionCallback && !HasInstructionMethod),
                "a JIT rewrite callback must be either a callable or a "
                "callback object");

            ErasedCallbacks callbacks;
            if constexpr(IsInstructionCallback)
            {
                callbacks.rewrite_instruction =
                    [](void *opaque, RewriteContext &context,
                       const GraphQueries &queries, const Block &block,
                       const Instruction &instruction) -> RewriteResult {
                    return std::invoke(*static_cast<CallbackType *>(opaque),
                                       context, queries, block, instruction);
                };
            }
            else
            {
                if constexpr(HasBlockParameterCallback)
                {
                    callbacks.block_parameter =
                        [](void *opaque, RewriteContext &context,
                           const GraphQueries &queries,
                           const BlockParameterJoin &join)
                        -> BlockParameterRewrite {
                        return static_cast<CallbackType *>(opaque)
                            ->block_parameter(context, queries, join);
                    };
                }
                if constexpr(HasBlockEntryCallback)
                {
                    callbacks.at_block_entry =
                        [](void *opaque, RewriteContext &context,
                           const GraphQueries &queries,
                           const Block &block) -> RewriteInsertion {
                        return static_cast<CallbackType *>(opaque)
                            ->at_block_entry(context, queries, block);
                    };
                }
                if constexpr(HasBeforeInstructionCallback)
                {
                    callbacks.before_instruction =
                        [](void *opaque, RewriteContext &context,
                           const GraphQueries &queries, const Block &block,
                           const Instruction &instruction) -> RewriteInsertion {
                        return static_cast<CallbackType *>(opaque)
                            ->before_instruction(context, queries, block,
                                                 instruction);
                    };
                }
                if constexpr(HasInstructionMethod)
                {
                    callbacks.rewrite_instruction =
                        [](void *opaque, RewriteContext &context,
                           const GraphQueries &queries, const Block &block,
                           const Instruction &instruction) -> RewriteResult {
                        return static_cast<CallbackType *>(opaque)
                            ->rewrite_instruction(context, queries, block,
                                                  instruction);
                    };
                }
            }

            return this->template rewrite_instructions_erased <
                       HasBlockParameterCallback,
                   HasBlockEntryCallback, HasBeforeInstructionCallback,
                   IsInstructionCallback ||
                       HasInstructionMethod >
                           (traversal, input,
                            const_cast<void *>(static_cast<const void *>(
                                std::addressof(callback))),
                            callbacks);
        }

    private:
        struct ErasedCallbacks
        {
            BlockParameterRewrite (*block_parameter)(
                void *, RewriteContext &, const GraphQueries &,
                const BlockParameterJoin &) = nullptr;
            RewriteInsertion (*at_block_entry)(void *, RewriteContext &,
                                               const GraphQueries &,
                                               const Block &) = nullptr;
            RewriteInsertion (*before_instruction)(
                void *, RewriteContext &, const GraphQueries &, const Block &,
                const Instruction &) = nullptr;
            RewriteResult (*rewrite_instruction)(void *, RewriteContext &,
                                                 const GraphQueries &,
                                                 const Block &,
                                                 const Instruction &) = nullptr;
        };

        template <bool HasBlockParameterCallback, bool HasBlockEntryCallback,
                  bool HasBeforeInstructionCallback,
                  bool HasInstructionCallback>
        RewriteSummary
        rewrite_instructions_erased(InstructionTraversal traversal,
                                    RewriteInput input, void *callback,
                                    const ErasedCallbacks &callbacks);

        CompilationSession *session_;
        CompilationStorage *storage_;
        ControlFlowGraph *graph_;
        IRLevel target_ir_level_;

        struct StagedEdgeSplit
        {
            BlockEdge *original_edge;
            EdgeSplitPlacement placement;
            Block *block;
        };
        std::vector<StagedEdgeSplit> staged_edge_splits_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_GRAPH_REWRITER_H
