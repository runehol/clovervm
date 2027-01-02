#ifndef CL_JIT_CORE_BYTECODE_TRANSLATOR_H
#define CL_JIT_CORE_BYTECODE_TRANSLATOR_H

#include "bytecode/bytecode_decoder.h"
#include "jit/bytecode_state.h"
#include "jit/bytecode_temporary_liveness.h"
#include "jit/graph_builder.h"
#include "object_model/typed_value.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace cl
{
    enum class BarrierStrategy;
    class AttributeReadPlan;
    struct CallTargetGuard;
    class Function;
    class VirtualMachine;
}  // namespace cl

namespace cl::jit
{
    class CoreBytecodeTranslator
    {
    public:
        CoreBytecodeTranslator(VirtualMachine &vm,
                               const CodeObject &code_object,
                               GraphBuilder &builder)
            : vm_(vm), code_object_(code_object), builder_(builder),
              decoder_(code_object), liveness_(code_object, decoder_),
              state_tracker_(code_object)
        {
        }

        CoreBytecodeTranslator(const CoreBytecodeTranslator &) = delete;
        CoreBytecodeTranslator &
        operator=(const CoreBytecodeTranslator &) = delete;
        CoreBytecodeTranslator(CoreBytecodeTranslator &&) = delete;
        CoreBytecodeTranslator &operator=(CoreBytecodeTranslator &&) = delete;

        ControlFlowGraph *translate();

    private:
        using State = BytecodeState<ProgramValueRef>;

        State make_entry_state(Block *block);
        State make_block_entry_state(Block *block);
        ProgramValueRef emplace_state_parameter(Block *block,
                                                size_t state_position);

        void translate_block(const BytecodeBlock &bytecode_block);
        void annotate_loop_depths();
        void translate_sequential_instruction(
            Block *block, const BytecodeInstruction &instruction, State &state);
        void translate_control_instruction(
            Block *block, const BytecodeBlock &bytecode_block,
            const BytecodeInstruction &instruction, State &state);

        void emit_unsupported(Block *block,
                              const BytecodeInstruction &instruction,
                              const State &pre_instruction_state);
        bool lower_attribute_read(Block *block,
                                  const BytecodeInstruction &instruction,
                                  ProgramValueRef receiver, State &state,
                                  std::vector<ProgramValueRef> &outputs);
        ProgramValueRef emit_attribute_value(Block *block,
                                             TaggedValueRef receiver,
                                             const AttributeReadPlan &plan);
        void emit_method_pair(Block *block, const AttributeReadPlan &plan,
                              TaggedValueRef receiver, ProgramValueRef selected,
                              const State &state,
                              std::vector<ProgramValueRef> &outputs);
        enum class FunctionSource
        {
            DispatchKey,
            CachedFunction
        };
        struct ManagedCallTarget
        {
            TValue<Function> function;
            FunctionCallAdaptation adaptation;
            FunctionSource source;
        };
        bool supports_managed_call(const BytecodeInstruction &instruction,
                                   const ManagedCallTarget &target) const;
        void adapt_positional_arguments(Block *block,
                                        const ManagedCallTarget &target,
                                        std::vector<TaggedValueRef> &arguments);
        bool lower_call_positional(Block *block,
                                   const BytecodeInstruction &instruction,
                                   std::span<const ProgramValueRef> inputs,
                                   State &state,
                                   std::vector<ProgramValueRef> &outputs);
        TaggedValueRef guard_callable(Block *block,
                                      const CallTargetGuard &guard,
                                      ProgramValueRef callable,
                                      SnapshotRef snapshot);
        std::vector<TaggedValueRef>
        collect_positional_arguments(Block *block,
                                     const BytecodeInstruction &instruction,
                                     const FunctionCallInlineCache &cache,
                                     std::span<const ProgramValueRef> inputs,
                                     SnapshotRef snapshot, State &state);
        void append_default_arguments(Block *block, TValue<Function> function,
                                      std::vector<TaggedValueRef> &arguments);
        ProgramValueRef
        emit_managed_call(Block *block, const ManagedCallTarget &target,
                          TaggedValueRef dispatch_key,
                          std::span<const TaggedValueRef> arguments,
                          BytecodePCOffset return_pc);
        template <auto Specialize = nullptr>
        bool lower_operator(Block *block,
                            const BytecodeInstruction &instruction,
                            size_t managed_guard_count, State &state,
                            std::vector<ProgramValueRef> &outputs);
        TaggedValueRef guard_smi_operand(Block *block,
                                         const BytecodeInstruction &instruction,
                                         size_t index, SnapshotRef snapshot,
                                         State &state);
        template <auto Emit>
        static ProgramValueRef
        unary_smi(CoreBytecodeTranslator &t, Block *block,
                  const BytecodeInstruction &instruction, State &state);
        template <auto Emit>
        static ProgramValueRef
        binary_smi(CoreBytecodeTranslator &t, Block *block,
                   const BytecodeInstruction &instruction, State &state);

        static ProgramValueRef emit_pos(CoreBytecodeTranslator &, Block *,
                                        TaggedValueRef operand, SnapshotRef);
        static ProgramValueRef emit_neg(CoreBytecodeTranslator &t, Block *block,
                                        TaggedValueRef operand,
                                        SnapshotRef snapshot);
        static ProgramValueRef emit_invert(CoreBytecodeTranslator &t,
                                           Block *block, TaggedValueRef operand,
                                           SnapshotRef);
        template <typename Operation>
        static ProgramValueRef
        emit_binary(CoreBytecodeTranslator &t, Block *block, TaggedValueRef lhs,
                    TaggedValueRef rhs, SnapshotRef snapshot);

        static constexpr auto emit_add = emit_binary<AddSMIInstruction>;
        static constexpr auto emit_sub = emit_binary<SubSMIInstruction>;
        static constexpr auto emit_mul = emit_binary<MulSMIInstruction>;
        static constexpr auto emit_rshift = emit_binary<RShiftSMIInstruction>;
        static constexpr auto emit_lshift = emit_binary<LShiftSMIInstruction>;
        static constexpr auto emit_floordiv =
            emit_binary<FloorDivSMIInstruction>;
        static constexpr auto emit_mod = emit_binary<ModSMIInstruction>;
        static constexpr auto emit_and = emit_binary<AndSMIInstruction>;
        static constexpr auto emit_or = emit_binary<OrrSMIInstruction>;
        static constexpr auto emit_xor = emit_binary<EorSMIInstruction>;
        static constexpr auto emit_equal = emit_binary<EqualSMIInstruction>;
        static constexpr auto emit_not_equal =
            emit_binary<NotEqualSMIInstruction>;
        static constexpr auto emit_less = emit_binary<LessSMIInstruction>;
        static constexpr auto emit_less_equal =
            emit_binary<LessEqualSMIInstruction>;
        static constexpr auto emit_greater = emit_binary<GreaterSMIInstruction>;
        static constexpr auto emit_greater_equal =
            emit_binary<GreaterEqualSMIInstruction>;

        bool lower_cached_operator(Block *block,
                                   const BytecodeInstruction &instruction,
                                   const OperatorInlineCache &cache,
                                   size_t managed_guard_count, State &state,
                                   std::vector<ProgramValueRef> &outputs);
        bool lower_operator_managed_call(Block *block,
                                         const BytecodeInstruction &instruction,
                                         const OperatorInlineCache &cache,
                                         size_t guarded_argument_count,
                                         State &state,
                                         std::vector<ProgramValueRef> &outputs);
        bool lower_operator_trusted_call(Block *block,
                                         const BytecodeInstruction &instruction,
                                         const OperatorInlineCache &cache,
                                         State &state,
                                         std::vector<ProgramValueRef> &outputs);
        std::vector<TaggedValueRef>
        guard_operator_operands(Block *block,
                                const BytecodeInstruction &instruction,
                                const OperatorInlineCache &cache,
                                size_t guarded_argument_count, State &state);
        void
        emit_trusted_handler_call(Block *block,
                                  const OperatorInlineCache &cache,
                                  const TrustedHandlerMetadata &metadata,
                                  std::span<const TaggedValueRef> arguments,
                                  std::vector<ProgramValueRef> &outputs);
        std::optional<ProgramValueRef> try_emit_exact_float_operation(
            Block *block, const OperatorInlineCache &cache,
            const TrustedHandlerMetadata &metadata,
            std::span<const TaggedValueRef> arguments);
        TaggedValueRef lower_truthiness(Block *block,
                                        const BytecodeInstruction &instruction,
                                        ProgramValueRef value, State &state);
        InlineTagGuardInstruction
        emit_inline_tag_guard(Block *block, ProgramValueRef value,
                              SnapshotRef snapshot,
                              TaggedValueClass expected_class, State &state);
        struct Continuation
        {
            ProgramValueRef result;
            ProgramValueRef continuation;
            ProgramValueRef saved_operand;
        };

        ProgramValueRef snapshot_not_present(Block *block);
        SnapshotRef
        emit_snapshot(Block *block, BytecodePCOffset resume_pc_offset,
                      const State &state,
                      std::optional<Continuation> resume = std::nullopt);

        TaggedValueRef guard_attribute_receiver(
            Block *block, const BytecodeInstruction &instruction, State &state,
            ProgramValueRef receiver, Shape *shape, ValidityCell *validity);
        [[nodiscard]] TaggedValueRef
        emit_write_barrier(Block *block, TaggedValueRef owner,
                           TaggedValueRef child, BarrierStrategy strategy);
        void emit_slot_store(Block *block, TaggedValueRef owner,
                             TaggedValueRef value, StorageLocation location,
                             BarrierStrategy strategy);
        ProgramValueRef emit_slot_load(Block *block, TaggedValueRef owner,
                                       StorageLocation location);
        ProgramValueRef emit_constant(Block *block, Value value);
        BlockEdge *make_state_edge(Block *source, BytecodeBlockId target,
                                   const State &state);

        TaggedValueRef tagged(ProgramValueRef value) const
        {
            return TaggedValueRef(
                builder_.storage()->instruction(value.instruction_id()));
        }

        PointerRef pointer(ProgramValueRef value) const
        {
            return PointerRef(
                builder_.storage()->instruction(value.instruction_id()));
        }

        VirtualMachine &vm_;
        const CodeObject &code_object_;
        GraphBuilder &builder_;
        BytecodeDecoder decoder_;
        BytecodeTemporaryLiveness liveness_;
        uint32_t instruction_index_ = 0;
        std::optional<ProgramValueRef> snapshot_not_present_;
        std::vector<BytecodeBlockId> loop_jump_sources_;
        BytecodeStateTracker<ProgramValueRef> state_tracker_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_CORE_BYTECODE_TRANSLATOR_H
