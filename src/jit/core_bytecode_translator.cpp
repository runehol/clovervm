#include "jit/core_bytecode_translator.h"

#include "builtin_types/module_object.h"
#include "builtin_types/tuple.h"
#include "gc/write_barrier.h"
#include "import_system/module_global_cache.h"
#include "object_model/attribute_cache.h"
#include "object_model/function.h"
#include "object_model/static_method.h"
#include "object_model/validity_cell.h"
#include "runtime/call_adaptation.h"
#include "runtime/call_target.h"
#include "runtime/fatal.h"
#include "runtime/virtual_machine.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    ControlFlowGraph *CoreBytecodeTranslator::translate()
    {
        const std::vector<BytecodeBlock> &bytecode_blocks = decoder_.blocks();
        assert(!bytecode_blocks.empty());
        assert(
            bytecode_blocks[decoder_.entry_block_id()].predecessors().empty());

        builder_.set_bytecode_state_order(state_tracker_.order());
        builder_.emplace_n_blocks(bytecode_blocks.size());
        for(BytecodeBlockId handler: decoder_.exception_handler_block_ids())
        {
            builder_.register_exception_entry_block(builder_.block_at(handler));
        }
        for(const BytecodeBlock &bytecode_block: bytecode_blocks)
        {
            translate_block(bytecode_block);
        }
        annotate_loop_depths();
        return builder_.finalize();
    }

    void CoreBytecodeTranslator::annotate_loop_depths()
    {
        if(loop_jump_sources_.empty())
            return;

        // In reverse bytecode order the first jump to a header is its
        // last backedge. Short-circuit conditions can have several.
        std::vector<bool> headers(decoder_.blocks().size());
        uint32_t depth = 0;
        for(const BytecodeBlock &block: std::views::reverse(decoder_.blocks()))
        {
            if(!loop_jump_sources_.empty() &&
               loop_jump_sources_.back() == block.id())
            {
                loop_jump_sources_.pop_back();
                // The decoder puts the jump target after any fallthrough.
                const BytecodeBlockId header = block.successors().back();
                if(header <= block.id() && !headers[header])
                {
                    headers[header] = true;
                    ++depth;
                }
            }
            // Include both endpoints, even for a single-block loop.
            builder_.set_loop_depth(builder_.block_at(block.id()), depth);
            if(headers[block.id()])
                --depth;
        }
        assert(depth == 0);
    }

    CoreBytecodeTranslator::State
    CoreBytecodeTranslator::make_entry_state(Block *block)
    {
        std::vector<ProgramValueRef> parameters;
        parameters.reserve(state_tracker_.n_parameters());
        for(uint32_t index = 0; index < state_tracker_.n_parameters(); ++index)
        {
            (void)index;
            parameters.emplace_back(
                builder_.emplace_parameter<ParameterInstruction>(block));
        }

        std::vector<ProgramValueRef> frame_header;
        frame_header.reserve(FrameAboveFpSlots);
        for(int32_t frame_offset = FrameHeaderPreviousFpOffset;
            frame_offset <= FrameHeaderCompiledReturnPcOffset; ++frame_offset)
        {
            frame_header.push_back(emplace_state_parameter(
                block, state_tracker_.order().position_for_frame_offset(
                           frame_offset)));
        }

        // Only CopyFreeVars consumes the incoming function. Otherwise
        // an early side exit recovers not_present for the accumulator.
        ProgramValueRef incoming_accumulator =
            code_object_.n_freevars != 0
                ? emplace_state_parameter(
                      block, BytecodeStateOrder::AccumulatorPosition)
                : ProgramValueRef(
                      builder_.emplace_instruction<NotPresentInstruction>(
                          block));
        ProgramValueRef local_not_present(
            builder_.emplace_instruction<NotPresentInstruction>(block));
        ProgramValueRef temporary_not_present(
            builder_.emplace_instruction<NotPresentInstruction>(block));
        return state_tracker_.make_entry_state(
            parameters, frame_header, incoming_accumulator, local_not_present,
            temporary_not_present);
    }

    CoreBytecodeTranslator::State
    CoreBytecodeTranslator::make_block_entry_state(Block *block)
    {
        std::vector<ProgramValueRef> parameters;
        parameters.reserve(state_tracker_.block_parameter_count());
        for(size_t index = 0; index < state_tracker_.block_parameter_count();
            ++index)
        {
            parameters.push_back(emplace_state_parameter(block, index));
        }
        return state_tracker_.make_state_from_block_parameters(parameters);
    }

    ProgramValueRef
    CoreBytecodeTranslator::emplace_state_parameter(Block *block,
                                                    size_t state_position)
    {
        const BytecodeStateOrder &order = state_tracker_.order();
        if(state_position >= BytecodeStateOrder::FirstFramePosition)
        {
            int32_t frame_offset = order.frame_offset_at(state_position);
            if(frame_offset >= FrameHeaderPreviousFpOffset &&
               frame_offset <= FrameHeaderCompiledReturnPcOffset)
            {
                return ProgramValueRef(
                    builder_.emplace_parameter<ParameterPointerInstruction>(
                        block));
            }
        }
        return ProgramValueRef(
            builder_.emplace_parameter<ParameterInstruction>(block));
    }

    void
    CoreBytecodeTranslator::translate_block(const BytecodeBlock &bytecode_block)
    {
        Block *block = builder_.block_at(bytecode_block.id());
        State state = bytecode_block.id() == decoder_.entry_block_id()
                          ? make_entry_state(block)
                          : make_block_entry_state(block);

        liveness_.prepare_block(bytecode_block);
        instruction_index_ = 0;
        snapshot_not_present_.reset();
        for(const BytecodeInstruction &instruction:
            bytecode_block.instructions())
        {
            switch(instruction.control_flow())
            {
                case BytecodeControlFlow::Sequential:
                    translate_sequential_instruction(block, instruction, state);
                    break;

                case BytecodeControlFlow::ConditionalJump:
                case BytecodeControlFlow::UnconditionalJump:
                case BytecodeControlFlow::Terminator:
                    translate_control_instruction(block, bytecode_block,
                                                  instruction, state);
                    break;

                case BytecodeControlFlow::Invalid:
                    fatal("invalid decoded JIT bytecode control flow");
            }

            ++instruction_index_;
            if(!block->instructions().empty() &&
               block->instruction_at(block->instructions().size() - 1)
                   .is_block_terminator())
            {
                return;
            }
        }

        if(bytecode_block.successors().size() != 1)
        {
            fatal("sequential JIT bytecode block does not have exactly one "
                  "successor");
        }
        BlockEdge *edge =
            make_state_edge(block, bytecode_block.successors().front(), state);
        builder_.emplace_instruction<UnconditionalBranchInstruction>(block,
                                                                     edge);
    }

    static bool is_reflectable_operator(const BytecodeInstruction &instruction)
    {
        BytecodeCompoundRole role =
            bytecode_info(instruction.semantic_opcode()).compound_role;
        return role == BytecodeCompoundRole::BinaryOperator ||
               role == BytecodeCompoundRole::TernaryOperator;
    }

    void CoreBytecodeTranslator::translate_sequential_instruction(
        Block *block, const BytecodeInstruction &instruction, State &state)
    {
        std::vector<ProgramValueRef> inputs =
            state_tracker_.read(state, instruction.sources());
        std::vector<ProgramValueRef> outputs;

        switch(instruction.semantic_opcode())
        {
            case Bytecode::Enter:
                // make_entry_state already defines every ordinary logical slot
                // with NotPresent. Optimized-away slots need no clearing.
                assert(instruction.pc_offset() == 0);
                return;

            case Bytecode::LdaGlobal:
            case Bytecode::LdaGlobalTo:
                {
                    const ModuleGlobalReadInlineCache *cache =
                        instruction.module_global_read_cache();
                    assert(cache != nullptr);
                    if(!cache->matches())
                    {
                        emit_unsupported(block, instruction, state);
                        return;
                    }

                    SnapshotRef snapshot =
                        emit_snapshot(block, instruction.pc_offset(), state);
                    ProgramValueRef owner = emit_constant(
                        block, Value::from_oop(cache->slot.storage_owner));
                    TaggedValueRef checked(
                        builder_
                            .emplace_instruction<ValidityCellGuardInstruction>(
                                block, tagged(owner), snapshot,
                                cache->lookup_validity_cell));

                    // The cell protects the slot location. Rebinding can
                    // change its value while the cell remains valid.
                    outputs.push_back(emit_slot_load(
                        block, checked, cache->slot.storage_location));
                    break;
                }
            case Bytecode::LoadAttr:
            case Bytecode::LoadMethod:
                if(!lower_attribute_read(block, instruction, inputs.front(),
                                         state, outputs))
                    return;
                break;
            case Bytecode::StoreAttr:
                {
                    const AttributeMutationInlineCache *cache =
                        instruction.attribute_mutation_cache();
                    assert(cache != nullptr);
                    const AttributeMutationPlan &plan = cache->plan;
                    if(cache->receiver_shape == nullptr ||
                       cache->lookup_validity_cell == nullptr ||
                       !cache->lookup_validity_cell->is_valid() ||
                       plan.kind != AttributeMutationPlanKind::StoreExisting ||
                       plan.storage_owner != nullptr ||
                       cache->receiver_shape->has_flag(
                           ShapeFlag::IsClassObject))
                    {
                        emit_unsupported(block, instruction, state);
                        return;
                    }
                    TaggedValueRef checked = guard_attribute_receiver(
                        block, instruction, state, inputs[0],
                        cache->receiver_shape, cache->lookup_validity_cell);
                    emit_slot_store(block, checked, tagged(inputs[1]),
                                    plan.storage_location(),
                                    BarrierStrategy::ChildFirst);
                    break;
                }
            case Bytecode::LdaConstant:
                {
                    assert(instruction.operands().size() == 1);
                    int64_t index = instruction.operands()[0].value;
                    assert(index >= 0 &&
                           size_t(index) < code_object_.constant_table.size());
                    outputs.push_back(emit_constant(
                        block, code_object_.constant_table[index].value()));
                    break;
                }
            case Bytecode::LdaSmi:
            case Bytecode::MovSmi:
                assert(instruction.operands().back().kind ==
                       BytecodeOperandKind::Smi);
                outputs.push_back(emit_constant(
                    block,
                    Value::from_smi(instruction.operands().back().value)));
                break;
            case Bytecode::LdaTrue:
                outputs.push_back(emit_constant(block, Value::True()));
                break;
            case Bytecode::LdaFalse:
                outputs.push_back(emit_constant(block, Value::False()));
                break;
            case Bytecode::LdaNone:
                outputs.push_back(emit_constant(block, Value::None()));
                break;

            case Bytecode::Ldar:
            case Bytecode::Star:
            case Bytecode::Mov:
                assert(inputs.size() == 1);
                outputs.push_back(inputs.front());
                break;

            case Bytecode::ToBool:
            case Bytecode::ToBoolNot:
                {
                    auto result = lower_truthiness(block, instruction,
                                                   inputs.front(), state);
                    if(!result)
                        return;
                    outputs.push_back(*result);
                    break;
                }

            case Bytecode::TestIs:
                assert(inputs.size() == 2);
                outputs.emplace_back(
                    builder_.emplace_instruction<IsInstruction>(
                        block, tagged(inputs[0]), tagged(inputs[1])));
                break;

            case Bytecode::TestIsNot:
                assert(inputs.size() == 2);
                outputs.emplace_back(
                    builder_.emplace_instruction<IsNotInstruction>(
                        block, tagged(inputs[0]), tagged(inputs[1])));
                break;

            case Bytecode::Add:
            case Bytecode::InPlaceAdd:
            case Bytecode::AddSmi:
            case Bytecode::InPlaceAddSmi:
                if(!lower_operator<binary_smi<emit_add>>(block, instruction, 2,
                                                         state, outputs))
                    return;
                break;

            case Bytecode::Sub:
            case Bytecode::InPlaceSub:
            case Bytecode::SubSmi:
            case Bytecode::InPlaceSubSmi:
                if(!lower_operator<binary_smi<emit_sub>>(block, instruction, 2,
                                                         state, outputs))
                    return;
                break;

            case Bytecode::Mul:
            case Bytecode::InPlaceMul:
            case Bytecode::MulSmi:
            case Bytecode::InPlaceMulSmi:
                if(!lower_operator<binary_smi<emit_mul>>(block, instruction, 2,
                                                         state, outputs))
                    return;
                break;

            case Bytecode::RShift:
            case Bytecode::InPlaceRShift:
            case Bytecode::RShiftSmi:
            case Bytecode::InPlaceRShiftSmi:
                if(!lower_operator<binary_smi<emit_rshift>>(block, instruction,
                                                            2, state, outputs))
                    return;
                break;

            case Bytecode::LShift:
            case Bytecode::InPlaceLShift:
            case Bytecode::LShiftSmi:
            case Bytecode::InPlaceLShiftSmi:
                if(!lower_operator<binary_smi<emit_lshift>>(block, instruction,
                                                            2, state, outputs))
                    return;
                break;

            case Bytecode::FloorDiv:
            case Bytecode::InPlaceFloorDiv:
            case Bytecode::FloorDivSmi:
            case Bytecode::InPlaceFloorDivSmi:
                if(!lower_operator<binary_smi<emit_floordiv>>(
                       block, instruction, 2, state, outputs))
                    return;
                break;

            case Bytecode::Mod:
            case Bytecode::InPlaceMod:
            case Bytecode::ModSmi:
            case Bytecode::InPlaceModSmi:
                if(!lower_operator<binary_smi<emit_mod>>(block, instruction, 2,
                                                         state, outputs))
                    return;
                break;

            case Bytecode::And:
            case Bytecode::InPlaceAnd:
            case Bytecode::AndSmi:
            case Bytecode::InPlaceAndSmi:
                if(!lower_operator<binary_smi<emit_and>>(block, instruction, 2,
                                                         state, outputs))
                    return;
                break;

            case Bytecode::Or:
            case Bytecode::InPlaceOr:
            case Bytecode::OrSmi:
            case Bytecode::InPlaceOrSmi:
                if(!lower_operator<binary_smi<emit_or>>(block, instruction, 2,
                                                        state, outputs))
                    return;
                break;

            case Bytecode::Xor:
            case Bytecode::InPlaceXor:
            case Bytecode::XorSmi:
            case Bytecode::InPlaceXorSmi:
                if(!lower_operator<binary_smi<emit_xor>>(block, instruction, 2,
                                                         state, outputs))
                    return;
                break;

            case Bytecode::TestEqual:
                if(!lower_operator<binary_smi<emit_equal>>(block, instruction,
                                                           2, state, outputs))
                    return;
                break;

            case Bytecode::TestNotEqual:
                if(!lower_operator<binary_smi<emit_not_equal>>(
                       block, instruction, 2, state, outputs))
                    return;
                break;

            case Bytecode::TestLess:
                if(!lower_operator<binary_smi<emit_less>>(block, instruction, 2,
                                                          state, outputs))
                    return;
                break;

            case Bytecode::TestLessEqual:
                if(!lower_operator<binary_smi<emit_less_equal>>(
                       block, instruction, 2, state, outputs))
                    return;
                break;

            case Bytecode::TestGreater:
                if(!lower_operator<binary_smi<emit_greater>>(block, instruction,
                                                             2, state, outputs))
                    return;
                break;

            case Bytecode::TestGreaterEqual:
                if(!lower_operator<binary_smi<emit_greater_equal>>(
                       block, instruction, 2, state, outputs))
                    return;
                break;

            case Bytecode::GetItem:
            case Bytecode::GetItemFrom:
            case Bytecode::SetItem:
            case Bytecode::DelItem:
            case Bytecode::Contains:
                // The stored value is never part of the lookup key.
                if(!lower_operator(block, instruction, 2, state, outputs))
                    return;
                break;

            case Bytecode::Neg:
                if(!lower_operator<unary_smi<emit_neg>>(block, instruction, 1,
                                                        state, outputs))
                    return;
                break;

            case Bytecode::Pos:
                if(!lower_operator<unary_smi<emit_pos>>(block, instruction, 1,
                                                        state, outputs))
                    return;
                break;

            case Bytecode::Invert:
                if(!lower_operator<unary_smi<emit_invert>>(block, instruction,
                                                           1, state, outputs))
                    return;
                break;

            case Bytecode::CallSpecialMethod0:
            case Bytecode::CallSpecialMethod1:
            case Bytecode::CallSpecialMethod2:
            case Bytecode::CallSpecialMethod3:
                // Managed special methods resolve solely on the receiver.
                if(!lower_operator(block, instruction, 1, state, outputs))
                    return;
                break;

            case Bytecode::CallPositional:
            case Bytecode::CallMethodPositional:
                if(!lower_call_positional(block, instruction, inputs, state,
                                          outputs))
                    return;
                break;

            case Bytecode::Nop:
                break;

            default:
                // Operators without an SMI specialization can still replay
                // either kind of cached call. The modulus is never a key.
                if(is_reflectable_operator(instruction))
                {
                    if(!lower_operator(block, instruction, 2, state, outputs))
                        return;
                    break;
                }
                emit_unsupported(block, instruction, state);
                return;
        }

        state_tracker_.write(state, instruction.destinations(), outputs);
    }

    bool CoreBytecodeTranslator::lower_attribute_read(
        Block *block, const BytecodeInstruction &instruction,
        ProgramValueRef receiver, State &state,
        std::vector<ProgramValueRef> &outputs)
    {
        const AttributeReadInlineCache *cache =
            instruction.attribute_read_cache();
        assert(cache != nullptr);
        const AttributeReadPlan &plan = cache->plan;
        const bool method =
            instruction.semantic_opcode() == Bytecode::LoadMethod;
        if(cache->receiver_shape == nullptr ||
           cache->lookup_validity_cell == nullptr ||
           !cache->lookup_validity_cell->is_valid() ||
           (plan.kind != AttributeReadPlanKind::ReceiverSlot &&
            plan.kind != AttributeReadPlanKind::ConstantValue &&
            !(method && plan.splits_method_binding())))
        {
            emit_unsupported(block, instruction, state);
            return false;
        }

        TaggedValueRef checked = guard_attribute_receiver(
            block, instruction, state, receiver, cache->receiver_shape,
            cache->lookup_validity_cell);

        ProgramValueRef selected = emit_attribute_value(block, checked, plan);
        if(method)
            emit_method_pair(block, plan, checked, selected, state, outputs);
        else
            outputs.push_back(selected);
        return true;
    }

    ProgramValueRef CoreBytecodeTranslator::emit_attribute_value(
        Block *block, TaggedValueRef receiver, const AttributeReadPlan &plan)
    {
        if(plan.kind == AttributeReadPlanKind::ConstantValue)
            return emit_constant(block, plan.constant_or_getter);
        TaggedValueRef owner = receiver;
        if(plan.storage_owner != nullptr)
            owner = tagged(emit_constant(
                block,
                Value::from_oop(const_cast<Object *>(plan.storage_owner))));
        return emit_slot_load(block, owner, plan.storage_location);
    }

    void CoreBytecodeTranslator::emit_method_pair(
        Block *block, const AttributeReadPlan &plan, TaggedValueRef receiver,
        ProgramValueRef selected, const State &state,
        std::vector<ProgramValueRef> &outputs)
    {
        if(plan.kind == AttributeReadPlanKind::StaticMethodGet)
            outputs.emplace_back(
                builder_.emplace_instruction<LoadInlineSlotInstruction>(
                    block, tagged(selected), StaticMethod::kWrappedSlot));
        else
            outputs.push_back(selected);

        if(plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
            outputs.emplace_back(receiver);
        else
            outputs.emplace_back(
                builder_.emplace_instruction<NotPresentInstruction>(block));

        // Split binding writes only the pair. Ordinary reads also set the
        // accumulator.
        outputs.push_back(plan.splits_method_binding()
                              ? state_tracker_.value_at(
                                    state, BytecodeValueLocation::accumulator())
                              : selected);
    }

    TaggedValueRef CoreBytecodeTranslator::guard_attribute_receiver(
        Block *block, const BytecodeInstruction &instruction, State &state,
        ProgramValueRef receiver, Shape *shape, ValidityCell *validity)
    {
        SnapshotRef snapshot =
            emit_snapshot(block, instruction.pc_offset(), state);
        auto guarded =
            builder_.emplace_instruction<PointerAndShapeGuardInstruction>(
                block, tagged(receiver), snapshot, shape);
        auto checked =
            builder_.emplace_instruction<ValidityCellGuardInstruction>(
                block, TaggedValueRef(guarded), snapshot, validity);
        state_tracker_.replace_value(state, receiver, ProgramValueRef(checked));
        return TaggedValueRef(checked);
    }

    void CoreBytecodeTranslator::emit_slot_store(Block *block,
                                                 TaggedValueRef owner,
                                                 TaggedValueRef value,
                                                 StorageLocation location,
                                                 BarrierStrategy strategy)
    {
        StoreSlotSubkind kind = StoreSlotSubkind::StoreInlineSlot;
        if(location.kind == StorageKind::Overflow)
        {
            owner = TaggedValueRef(
                builder_.emplace_instruction<LoadOverflowStorageInstruction>(
                    block, owner));
            kind = StoreSlotSubkind::StoreOverflowSlot;
        }

        owner = emit_write_barrier(block, owner, value, strategy);
        builder_.emplace_instruction<StoreSlotInstruction>(
            block, kind, owner, value,
            static_cast<uint32_t>(location.physical_idx));
    }

    TaggedValueRef CoreBytecodeTranslator::emit_write_barrier(
        Block *block, TaggedValueRef owner, TaggedValueRef child,
        BarrierStrategy strategy)
    {
        switch(strategy)
        {
            case BarrierStrategy::ChildFirst:
                return TaggedValueRef(
                    builder_
                        .emplace_instruction<WriteBarrierChildFirstInstruction>(
                            block, owner, child));
            case BarrierStrategy::OwnerFirst:
                return TaggedValueRef(
                    builder_
                        .emplace_instruction<WriteBarrierOwnerFirstInstruction>(
                            block, owner, child));
            case BarrierStrategy::OwnerOnly:
                return TaggedValueRef(
                    builder_
                        .emplace_instruction<WriteBarrierOwnerOnlyInstruction>(
                            block, owner));
        }
        __builtin_unreachable();
    }

    ProgramValueRef
    CoreBytecodeTranslator::emit_slot_load(Block *block, TaggedValueRef owner,
                                           StorageLocation location)
    {
        const uint32_t index = static_cast<uint32_t>(location.physical_idx);
        if(location.kind == StorageKind::Inline)
            return ProgramValueRef(
                builder_.emplace_instruction<LoadInlineSlotInstruction>(
                    block, owner, index));
        auto storage =
            builder_.emplace_instruction<LoadOverflowStorageInstruction>(block,
                                                                         owner);
        return ProgramValueRef(
            builder_.emplace_instruction<LoadOverflowSlotInstruction>(
                block, TaggedValueRef(storage), index));
    }

    bool CoreBytecodeTranslator::supports_managed_call(
        const BytecodeInstruction &instruction,
        const ManagedCallTarget &target) const
    {
        // Exception search skips suspended compiled frames.
        if(code_object_.find_exception_handler(instruction.pc_offset()) ||
           vm_.requires_interpreted_caller(target.function))
            return false;

        switch(target.adaptation)
        {
            case FunctionCallAdaptation::FixedArity:
            case FunctionCallAdaptation::Defaultable:
                return true;
            case FunctionCallAdaptation::Full:
                return false;
        }
        __builtin_unreachable();
    }

    bool CoreBytecodeTranslator::lower_call_positional(
        Block *block, const BytecodeInstruction &instruction,
        std::span<const ProgramValueRef> inputs, State &state,
        std::vector<ProgramValueRef> &outputs)
    {
        const FunctionCallInlineCache *cache =
            instruction.function_call_cache();
        assert(cache != nullptr);
        if(cache->guard.kind != CallTargetGuardKind::ExactCallable ||
           cache->receiver_binding != ReceiverBinding::None)
        {
            emit_unsupported(block, instruction, state);
            return false;
        }

        ManagedCallTarget target{TValue<Function>::from_oop(cache->function),
                                 adaptation_kind(cache->adaptation_entry),
                                 cache->guard.identity == cache->function
                                     ? FunctionSource::DispatchKey
                                     : FunctionSource::CachedFunction};
        if(!supports_managed_call(instruction, target))
        {
            emit_unsupported(block, instruction, state);
            return false;
        }

        SnapshotRef snapshot =
            emit_snapshot(block, instruction.pc_offset(), state);
        TaggedValueRef checked =
            guard_callable(block, cache->guard, inputs.front(), snapshot);
        std::vector<TaggedValueRef> arguments = collect_positional_arguments(
            block, instruction, *cache, inputs, snapshot, state);
        adapt_positional_arguments(block, target, arguments);
        outputs.push_back(emit_managed_call(block, target, checked, arguments,
                                            instruction.next_pc_offset()));
        return true;
    }

    void CoreBytecodeTranslator::adapt_positional_arguments(
        Block *block, const ManagedCallTarget &target,
        std::vector<TaggedValueRef> &arguments)
    {
        switch(target.adaptation)
        {
            case FunctionCallAdaptation::FixedArity:
                return;
            case FunctionCallAdaptation::Defaultable:
                append_default_arguments(block, target.function, arguments);
                return;
            case FunctionCallAdaptation::Full:
                __builtin_unreachable();
        }
    }

    TaggedValueRef CoreBytecodeTranslator::guard_callable(
        Block *block, const CallTargetGuard &guard, ProgramValueRef callable,
        SnapshotRef snapshot)
    {
        Object *identity = static_cast<Object *>(guard.identity);
        ProgramValueRef expected =
            emit_constant(block, Value::from_oop(identity));
        TaggedValueRef checked(
            builder_.emplace_instruction<ValueGuardInstruction>(
                block, tagged(callable), tagged(expected), snapshot));
        ValidityCell *cell = guard.validity_cell;
        if(cell && cell->dependency_mutability() ==
                       ValidityCellDependencyMutability::Mutable)
            checked = TaggedValueRef(
                builder_.emplace_instruction<ValidityCellGuardInstruction>(
                    block, checked, snapshot, cell));
        return checked;
    }

    std::vector<TaggedValueRef>
    CoreBytecodeTranslator::collect_positional_arguments(
        Block *block, const BytecodeInstruction &instruction,
        const FunctionCallInlineCache &cache,
        std::span<const ProgramValueRef> inputs, SnapshotRef snapshot,
        State &state)
    {
        std::vector<TaggedValueRef> arguments;
        arguments.reserve(cache.function->call_signature.function.n_parameters);
        auto remaining = inputs.subspan(1);
        if(instruction.semantic_opcode() == Bytecode::CallMethodPositional)
        {
            ProgramValueRef receiver = remaining.front();
            remaining = remaining.subspan(1);
            // The cached arity counts self when the receiver is present.
            if(cache.n_args == remaining.size() + 1)
            {
                arguments.emplace_back(
                    emit_inline_tag_guard(block, receiver, snapshot,
                                          TaggedValueClass::pointer(), state));
            }
            else
            {
                assert(cache.n_args == remaining.size());
                emit_inline_tag_guard(block, receiver, snapshot,
                                      TaggedValueClass::not_present(), state);
            }
        }
        for(ProgramValueRef argument: remaining)
            arguments.push_back(tagged(argument));
        return arguments;
    }

    void CoreBytecodeTranslator::append_default_arguments(
        Block *block, TValue<Function> function,
        std::vector<TaggedValueRef> &arguments)
    {
        // The guarded target's defaults tuple is fixed for its lifetime.
        // Replacing it would require invalidating this specialization.
        const FunctionSignature &signature =
            function.extract()->call_signature.function;
        TValue<Tuple> defaults =
            function.extract()->default_parameters.value().value();
        for(size_t slot = arguments.size(); slot < signature.n_parameters;
            ++slot)
        {
            assert(function.extract()->has_default_for_parameter(slot));
            Value value = defaults.extract()->item_unchecked(
                slot - signature.first_default_slot);
            arguments.push_back(tagged(emit_constant(block, value)));
        }
    }

    ProgramValueRef CoreBytecodeTranslator::emit_managed_call(
        Block *block, const ManagedCallTarget &target,
        TaggedValueRef dispatch_key, std::span<const TaggedValueRef> arguments,
        BytecodePCOffset return_pc)
    {
        CodeObject *code = target.function.extract()->code_object.extract();
        if(code->has_jit_code() && code->n_freevars == 0)
        {
            return ProgramValueRef(
                builder_.emplace_instruction<DirectManagedCallInstruction>(
                    block, dispatch_key, arguments, code->get_jit_code(),
                    return_pc));
        }
        else
        {
            TaggedValueRef function =
                target.source == FunctionSource::DispatchKey
                    ? dispatch_key
                    : tagged(emit_constant(block, target.function.raw_value()));
            return ProgramValueRef(
                builder_.emplace_instruction<IndirectManagedCallInstruction>(
                    block, dispatch_key, function, arguments, return_pc));
        }
    }

    static std::optional<Value>
    operator_immediate(const BytecodeInstruction &instruction)
    {
        if(bytecode_info(instruction.semantic_opcode()).format !=
           BytecodeFormat::SmiOperatorCacheWithContinuation)
            return std::nullopt;
        return Value::from_smi(instruction.operands()[0].value);
    }

    template <auto Specialize>
    bool CoreBytecodeTranslator::lower_operator(
        Block *block, const BytecodeInstruction &instruction,
        size_t managed_guard_count, State &state,
        std::vector<ProgramValueRef> &outputs)
    {
        const OperatorInlineCache &cache = *instruction.operator_cache();
        if(!cache.empty())
        {
            std::optional<ProgramValueRef> result = lower_cached_operator(
                block, instruction, cache, managed_guard_count, state);
            if(!result)
                return false;
            outputs.push_back(*result);
            return true;
        }

        if constexpr(Specialize == nullptr)
        {
            emit_unsupported(block, instruction, state);
            return false;
        }
        else
        {
            outputs.push_back(Specialize(*this, block, instruction, state));
            return true;
        }
    }

    TaggedValueRef CoreBytecodeTranslator::guard_smi_operand(
        Block *block, const BytecodeInstruction &instruction, size_t index,
        SnapshotRef snapshot, State &state)
    {
        ProgramValueRef value =
            state_tracker_.value_at(state, instruction.sources()[index]);
        return TaggedValueRef(emit_inline_tag_guard(
            block, value, snapshot, TaggedValueClass::smi(), state));
    }

    template <auto Emit>
    ProgramValueRef
    CoreBytecodeTranslator::unary_smi(CoreBytecodeTranslator &t, Block *block,
                                      const BytecodeInstruction &instruction,
                                      State &state)
    {
        SnapshotRef snapshot =
            t.emit_snapshot(block, instruction.pc_offset(), state);
        TaggedValueRef operand =
            t.guard_smi_operand(block, instruction, 0, snapshot, state);
        return Emit(t, block, operand, snapshot);
    }

    template <auto Emit>
    ProgramValueRef
    CoreBytecodeTranslator::binary_smi(CoreBytecodeTranslator &t, Block *block,
                                       const BytecodeInstruction &instruction,
                                       State &state)
    {
        SnapshotRef snapshot =
            t.emit_snapshot(block, instruction.pc_offset(), state);
        TaggedValueRef lhs =
            t.guard_smi_operand(block, instruction, 0, snapshot, state);
        std::optional<Value> immediate = operator_immediate(instruction);
        TaggedValueRef rhs =
            immediate
                ? t.tagged(t.emit_constant(block, *immediate))
                : t.guard_smi_operand(block, instruction, 1, snapshot, state);
        return Emit(t, block, lhs, rhs, snapshot);
    }

    ProgramValueRef CoreBytecodeTranslator::emit_pos(CoreBytecodeTranslator &,
                                                     Block *,
                                                     TaggedValueRef operand,
                                                     SnapshotRef)
    {
        return ProgramValueRef(operand);
    }

    ProgramValueRef CoreBytecodeTranslator::emit_neg(CoreBytecodeTranslator &t,
                                                     Block *block,
                                                     TaggedValueRef operand,
                                                     SnapshotRef snapshot)
    {
        TaggedValueRef zero =
            t.tagged(t.emit_constant(block, Value::from_smi(0)));
        return ProgramValueRef(
            t.builder_.emplace_instruction<SubSMIInstruction>(
                block, zero, operand, snapshot));
    }

    ProgramValueRef
    CoreBytecodeTranslator::emit_invert(CoreBytecodeTranslator &t, Block *block,
                                        TaggedValueRef operand, SnapshotRef)
    {
        TaggedValueRef mask =
            t.tagged(t.emit_constant(block, Value::from_smi(-1)));
        return ProgramValueRef(
            t.builder_.emplace_instruction<EorSMIInstruction>(block, operand,
                                                              mask));
    }

    template <typename Operation>
    ProgramValueRef
    CoreBytecodeTranslator::emit_binary(CoreBytecodeTranslator &t, Block *block,
                                        TaggedValueRef lhs, TaggedValueRef rhs,
                                        SnapshotRef snapshot)
    {
        if constexpr(requires { Operation::snapshot_operand_index; })
            return ProgramValueRef(t.builder_.emplace_instruction<Operation>(
                block, lhs, rhs, snapshot));
        else
            return ProgramValueRef(
                t.builder_.emplace_instruction<Operation>(block, lhs, rhs));
    }

    std::optional<ProgramValueRef>
    CoreBytecodeTranslator::lower_cached_operator(
        Block *block, const BytecodeInstruction &instruction,
        const OperatorInlineCache &cache, size_t managed_guard_count,
        State &state)
    {
        const bool reflectable = is_reflectable_operator(instruction);
        const size_t lookup_count = reflectable ? 2 : 1;
        for(size_t i = 0; i < lookup_count; ++i)
        {
            ValidityCell *cell = cache.operand_lookup_validity_cells[i];
            if(!cell || !cell->is_valid())
            {
                emit_unsupported(block, instruction, state);
                return std::nullopt;
            }
        }
        if(auto rhs = operator_immediate(instruction);
           rhs && ShapeKey::from_value(*rhs) != cache.operand_shape_keys[1])
        {
            emit_unsupported(block, instruction, state);
            return std::nullopt;
        }
        if(!cache.trusted_handler.is_null())
            return lower_operator_trusted_call(block, instruction, cache,
                                               state);
        return lower_operator_managed_call(block, instruction, cache,
                                           managed_guard_count, state);
    }

    std::optional<ProgramValueRef>
    CoreBytecodeTranslator::lower_operator_managed_call(
        Block *block, const BytecodeInstruction &instruction,
        const OperatorInlineCache &cache, size_t guarded_argument_count,
        State &state)
    {
        const bool reflectable = is_reflectable_operator(instruction);
        assert(!cache.reflected_untrusted_call || reflectable);
        if(!cache.function)
        {
            emit_unsupported(block, instruction, state);
            return std::nullopt;
        }
        ManagedCallTarget target{TValue<Function>::from_oop(cache.function),
                                 cache.adaptation,
                                 FunctionSource::CachedFunction};
        if(!supports_managed_call(instruction, target))
        {
            emit_unsupported(block, instruction, state);
            return std::nullopt;
        }

        auto arguments = guard_operator_operands(block, instruction, cache,
                                                 guarded_argument_count, state);
        // The IC guards operands in bytecode order. Only the call uses
        // reflected receiver order.
        if(cache.reflected_untrusted_call)
            std::swap(arguments[0], arguments[1]);
        TaggedValueRef receiver = arguments.front();
        // Membership always passes (container, needle), including calls
        // to the VM's iteration and sequence fallback functions.
        if(!cache.has_self &&
           instruction.semantic_opcode() != Bytecode::Contains)
            arguments.erase(arguments.begin());
        assert(arguments.size() == cache.n_args);
        adapt_positional_arguments(block, target, arguments);
        BytecodePCOffset return_pc =
            instruction.continuation_pc_offset().value_or(
                instruction.next_pc_offset());
        ProgramValueRef result =
            emit_managed_call(block, target, receiver, arguments, return_pc);
        if(reflectable)
        {
            // The call has already run. Retry at the continuation with its
            // result and the original accumulator, never at the operator.
            SnapshotRef retry = emit_snapshot(
                block, return_pc, state,
                Continuation{
                    .result = result,
                    .continuation = emit_constant(
                        block, Value::from_smi(cache.resume_index)),
                    .saved_operand = state_tracker_.value_at(
                        state, BytecodeValueLocation::accumulator()),
                });
            result = ProgramValueRef(
                builder_.emplace_instruction<CheckNotImplementedInstruction>(
                    block, tagged(result), retry));
        }
        return result;
    }

    std::optional<ProgramValueRef>
    CoreBytecodeTranslator::lower_operator_trusted_call(
        Block *block, const BytecodeInstruction &instruction,
        const OperatorInlineCache &cache, State &state)
    {
        const TrustedHandlerMetadata &metadata = cache.trusted_handler_metadata;
        const size_t arity = instruction.sources().size() +
                             operator_immediate(instruction).has_value();
        // Compiled frames cannot catch locally yet.
        if(arity != static_cast<size_t>(metadata.arity) ||
           (has_trusted_handler_effects(metadata.effects,
                                        TrustedHandlerEffects::MayRaise) &&
            code_object_.find_exception_handler(instruction.pc_offset())))
        {
            emit_unsupported(block, instruction, state);
            return std::nullopt;
        }

        auto arguments = guard_operator_operands(
            block, instruction, cache,
            metadata.arity == TrustedHandlerArity::Unary ? 1 : 2, state);
        return emit_trusted_handler_call(block, cache, metadata, arguments);
    }

    std::vector<TaggedValueRef> CoreBytecodeTranslator::guard_operator_operands(
        Block *block, const BytecodeInstruction &instruction,
        const OperatorInlineCache &cache, size_t guarded_argument_count,
        State &state)
    {
        SnapshotRef snapshot =
            emit_snapshot(block, instruction.pc_offset(), state);
        const size_t dynamic_count =
            std::min(guarded_argument_count, instruction.sources().size());
        for(size_t index = 0; index < dynamic_count; ++index)
        {
            BytecodeValueLocation source = instruction.sources()[index];
            ProgramValueRef value = state_tracker_.value_at(state, source);
            ShapeKey shape_key = cache.operand_shape_keys[index];
            if(shape_key.is_inline())
            {
                emit_inline_tag_guard(block, value, snapshot,
                                      TaggedValueClass::masked_equal(
                                          uint8_t(value_tag_mask),
                                          uint8_t(shape_key.inline_tag())),
                                      state);
            }
            else
            {
                ShapeGuardInstruction guard =
                    builder_
                        .emplace_instruction<PointerAndShapeGuardInstruction>(
                            block, tagged(value), snapshot,
                            vm_.shape_for_key(shape_key));
                state_tracker_.replace_value(state, value,
                                             ProgramValueRef(guard));
            }
        }

        auto guard_lookup = [&](size_t index, ProgramValueRef value) {
            ValidityCell *validity = cache.operand_lookup_validity_cells[index];
            if(!validity || validity->dependency_mutability() ==
                                ValidityCellDependencyMutability::Immutable)
                return value;
            return ProgramValueRef(
                builder_.emplace_instruction<ValidityCellGuardInstruction>(
                    block, tagged(value), snapshot, validity));
        };
        for(size_t index = 0; index < dynamic_count; ++index)
        {
            ProgramValueRef value =
                state_tracker_.value_at(state, instruction.sources()[index]);
            ProgramValueRef checked = guard_lookup(index, value);
            if(checked != value)
                state_tracker_.replace_value(state, value, checked);
        }

        std::vector<TaggedValueRef> arguments;
        auto rhs = operator_immediate(instruction);
        arguments.reserve(instruction.sources().size() + rhs.has_value());
        for(BytecodeValueLocation source: instruction.sources())
            arguments.push_back(tagged(state_tracker_.value_at(state, source)));
        if(rhs)
            arguments.push_back(
                tagged(guard_lookup(1, emit_constant(block, *rhs))));
        return arguments;
    }

    ProgramValueRef CoreBytecodeTranslator::emit_trusted_handler_call(
        Block *block, const OperatorInlineCache &cache,
        const TrustedHandlerMetadata &metadata,
        std::span<const TaggedValueRef> arguments)
    {
        assert((metadata.arity == TrustedHandlerArity::Unary &&
                arguments.size() == 1) ||
               (metadata.arity == TrustedHandlerArity::Binary &&
                arguments.size() == 2) ||
               (metadata.arity == TrustedHandlerArity::Ternary &&
                arguments.size() == 3));
        if(std::optional<ProgramValueRef> specialized =
               try_emit_exact_float_operation(block, cache, metadata,
                                              arguments))
            return *specialized;
        NativeCallTarget target{cache.trusted_handler.target(metadata.arity),
                                metadata.effects};
        return ProgramValueRef(
            builder_.emplace_instruction<NativeCallInstruction>(
                block, arguments, target));
    }

    std::optional<ProgramValueRef>
    CoreBytecodeTranslator::try_emit_exact_float_operation(
        Block *block, const OperatorInlineCache &cache,
        const TrustedHandlerMetadata &metadata,
        std::span<const TaggedValueRef> arguments)
    {
        ShapeKey float_shape_key =
            ShapeKey::from_shape(vm_.float_class()->get_instance_root_shape());
        if(cache.operand_shape_keys[0] != float_shape_key)
        {
            return std::nullopt;
        }

        if(metadata.arity == TrustedHandlerArity::Unary &&
           arguments.size() == 1)
        {
            switch(metadata.semantics)
            {
                case TrustedHandlerSemantics::Pos:
                    return ProgramValueRef(arguments[0]);

                case TrustedHandlerSemantics::Neg:
                    {
                        UnboxF64Instruction source =
                            builder_.emplace_instruction<UnboxF64Instruction>(
                                block, arguments[0]);
                        NegF64Instruction neg =
                            builder_.emplace_instruction<NegF64Instruction>(
                                block, F64Ref(source));
                        return ProgramValueRef(
                            builder_.emplace_instruction<BoxF64Instruction>(
                                block, F64Ref(neg)));
                    }

                default:
                    return std::nullopt;
            }
        }

        if(metadata.arity != TrustedHandlerArity::Binary ||
           arguments.size() != 2 ||
           cache.operand_shape_keys[1] != float_shape_key)
        {
            return std::nullopt;
        }

        std::optional<BinaryArithmeticF64Subkind> arithmetic;
        std::optional<BinaryComparisonF64Subkind> comparison;
        switch(metadata.semantics)
        {
            case TrustedHandlerSemantics::Add:
                arithmetic = BinaryArithmeticF64Subkind::AddF64;
                break;
            case TrustedHandlerSemantics::Sub:
                arithmetic = BinaryArithmeticF64Subkind::SubF64;
                break;
            case TrustedHandlerSemantics::Mul:
                arithmetic = BinaryArithmeticF64Subkind::MulF64;
                break;
            case TrustedHandlerSemantics::Equal:
                comparison = BinaryComparisonF64Subkind::EqualF64;
                break;
            case TrustedHandlerSemantics::NotEqual:
                comparison = BinaryComparisonF64Subkind::NotEqualF64;
                break;
            case TrustedHandlerSemantics::Less:
                comparison = BinaryComparisonF64Subkind::LessF64;
                break;
            case TrustedHandlerSemantics::LessEqual:
                comparison = BinaryComparisonF64Subkind::LessEqualF64;
                break;
            case TrustedHandlerSemantics::Greater:
                comparison = BinaryComparisonF64Subkind::GreaterF64;
                break;
            case TrustedHandlerSemantics::GreaterEqual:
                comparison = BinaryComparisonF64Subkind::GreaterEqualF64;
                break;
            default:
                return std::nullopt;
        }

        UnboxF64Instruction lhs =
            builder_.emplace_instruction<UnboxF64Instruction>(block,
                                                              arguments[0]);
        UnboxF64Instruction rhs =
            builder_.emplace_instruction<UnboxF64Instruction>(block,
                                                              arguments[1]);
        if(arithmetic.has_value())
        {
            BinaryArithmeticF64Instruction result =
                builder_.emplace_instruction<BinaryArithmeticF64Instruction>(
                    block, *arithmetic, F64Ref(lhs), F64Ref(rhs));
            return ProgramValueRef(
                builder_.emplace_instruction<BoxF64Instruction>(
                    block, F64Ref(result)));
        }

        assert(comparison.has_value());
        return ProgramValueRef(
            builder_.emplace_instruction<BinaryComparisonF64Instruction>(
                block, *comparison, F64Ref(lhs), F64Ref(rhs)));
    }

    InlineTagGuardInstruction CoreBytecodeTranslator::emit_inline_tag_guard(
        Block *block, ProgramValueRef value, SnapshotRef snapshot,
        TaggedValueClass expected_class, State &state)
    {
        InlineTagGuardInstruction guard =
            builder_.emplace_instruction<InlineTagGuardInstruction>(
                block, tagged(value), snapshot, expected_class);
        state_tracker_.replace_value(state, value, ProgramValueRef(guard));
        return guard;
    }

    std::optional<TaggedValueRef> CoreBytecodeTranslator::lower_truthiness(
        Block *block, const BytecodeInstruction &instruction,
        ProgramValueRef value, State &state)
    {
        const OperatorInlineCache &cache = *instruction.operator_cache();
        const bool branch =
            instruction.control_flow() == BytecodeControlFlow::ConditionalJump;
        const bool invert =
            instruction.semantic_opcode() == Bytecode::ToBoolNot;
        if(cache.empty())
        {
            SnapshotRef snapshot =
                emit_snapshot(block, instruction.pc_offset(), state);
            value = ProgramValueRef(emit_inline_tag_guard(
                block, value, snapshot, TaggedValueClass::any_inline(), state));
        }
        else
        {
            auto result =
                lower_cached_operator(block, instruction, cache, 1, state);
            if(!result)
                return std::nullopt;

            // Validation resumes after the call. A jump also needs the
            // original receiver for the short-circuit result.
            SnapshotRef resume = emit_snapshot(
                block, *instruction.continuation_pc_offset(), state,
                Continuation{
                    .result = *result,
                    .continuation = emit_constant(
                        block,
                        Value::from_smi(int64_t(cache.truth_result_kind))),
                    .saved_operand =
                        branch
                            ? state_tracker_.value_at(
                                  state, BytecodeValueLocation::accumulator())
                            : snapshot_not_present(block),
                });
            switch(cache.truth_result_kind)
            {
                case TruthResultKind::Bool:
                    value = ProgramValueRef(emit_inline_tag_guard(
                        block, *result, resume, TaggedValueClass::boolean(),
                        state));
                    if(instruction.semantic_opcode() == Bytecode::ToBool)
                        return tagged(value);
                    break;
                case TruthResultKind::Length:
                    {
                        auto length = emit_inline_tag_guard(
                            block, *result, resume,
                            TaggedValueClass::smi_or_boolean(), state);
                        value = ProgramValueRef(builder_.emplace_instruction<
                                                NonNegativeGuardInstruction>(
                            block, TaggedValueRef(length), resume));
                        break;
                    }
            }
        }
        if(branch)
            return tagged(value);
        InlineTruthinessSubkind kind =
            invert ? InlineTruthinessSubkind::InlineFalsy
                   : InlineTruthinessSubkind::InlineTruthy;
        return TaggedValueRef(
            builder_.emplace_instruction<InlineTruthinessInstruction>(
                block, kind, tagged(value)));
    }

    void CoreBytecodeTranslator::translate_control_instruction(
        Block *block, const BytecodeBlock &bytecode_block,
        const BytecodeInstruction &instruction, State &state)
    {
        std::vector<ProgramValueRef> inputs =
            state_tracker_.read(state, instruction.sources());

        switch(instruction.semantic_opcode())
        {
            case Bytecode::Return:
                assert(inputs.size() == 1);
                builder_.emplace_instruction<ReturnInstruction>(
                    block, tagged(inputs.front()),
                    pointer(state_tracker_.value_at(
                        state, BytecodeValueLocation::stack_slot(
                                   FrameHeaderPreviousFpOffset))));
                return;

            case Bytecode::LoopJump:
                loop_jump_sources_.push_back(bytecode_block.id());
                builder_.emplace_instruction<PollInstruction>(block);
                [[fallthrough]];
            case Bytecode::Jump:
                {
                    assert(bytecode_block.successors().size() == 1);
                    BlockEdge *edge = make_state_edge(
                        block, bytecode_block.successors().front(), state);
                    builder_
                        .emplace_instruction<UnconditionalBranchInstruction>(
                            block, edge);
                    return;
                }

            case Bytecode::LoopJumpIfTrue:
            case Bytecode::LoopJumpIfFalse:
                loop_jump_sources_.push_back(bytecode_block.id());
                builder_.emplace_instruction<PollInstruction>(block);
                [[fallthrough]];
            case Bytecode::JumpIfTrue:
            case Bytecode::JumpIfFalse:
                {
                    assert(inputs.size() == 1);
                    assert(bytecode_block.successors().size() == 2);

                    auto condition = lower_truthiness(block, instruction,
                                                      inputs.front(), state);
                    if(!condition)
                        return;

                    bool jump_if_true =
                        instruction.semantic_opcode() == Bytecode::JumpIfTrue ||
                        instruction.semantic_opcode() ==
                            Bytecode::LoopJumpIfTrue;
                    size_t true_successor = jump_if_true ? 1 : 0;
                    size_t false_successor = jump_if_true ? 0 : 1;
                    BlockEdge *true_edge = make_state_edge(
                        block, bytecode_block.successors()[true_successor],
                        state);
                    BlockEdge *false_edge = make_state_edge(
                        block, bytecode_block.successors()[false_successor],
                        state);
                    builder_.emplace_instruction<ConditionalBranchInstruction>(
                        block, *condition, true_edge, false_edge);
                    return;
                }

            default:
                break;
        }

        emit_unsupported(block, instruction, state);
    }

    void CoreBytecodeTranslator::emit_unsupported(
        Block *block, const BytecodeInstruction &instruction,
        const State &pre_instruction_state)
    {
        SnapshotRef snapshot = emit_snapshot(block, instruction.pc_offset(),
                                             pre_instruction_state);
        builder_.emplace_instruction<ResumeInInterpreterInstruction>(block,
                                                                     snapshot);
    }

    ProgramValueRef CoreBytecodeTranslator::snapshot_not_present(Block *block)
    {
        // A block-edge use would prevent sinking. Share a snapshot-only
        // NotPresent for empty continuation slots and dead temporaries.
        if(!snapshot_not_present_)
            snapshot_not_present_.emplace(
                builder_.emplace_instruction<NotPresentInstruction>(block));
        return *snapshot_not_present_;
    }

    SnapshotRef CoreBytecodeTranslator::emit_snapshot(
        Block *block, BytecodePCOffset resume_pc_offset, const State &state,
        std::optional<Continuation> resume)
    {
        std::vector<ProgramValueRef> captured =
            resume ? state_tracker_.continuation_snapshot_values(
                         state, resume->result, resume->continuation,
                         resume->saved_operand)
                   : state_tracker_.snapshot_values(
                         state, snapshot_not_present(block));
        uint32_t count = state_tracker_.n_temporaries();
        size_t first_temporary =
            state_tracker_.order().first_temporary_position();
        for(uint32_t i = 0; i < count; ++i)
        {
            if(!liveness_.live_before(instruction_index_, i))
                captured[first_temporary + i] = snapshot_not_present(block);
        }

        return SnapshotRef(builder_.emplace_instruction<SnapshotInstruction>(
            block, std::span<const ProgramValueRef>(captured),
            resume_pc_offset));
    }

    ProgramValueRef CoreBytecodeTranslator::emit_constant(Block *block,
                                                          Value value)
    {
        Value retained = builder_.retain_and_pin_value(value);
        return ProgramValueRef(
            builder_.emplace_instruction<ConstInstruction>(block, retained));
    }

    BlockEdge *CoreBytecodeTranslator::make_state_edge(Block *source,
                                                       BytecodeBlockId target,
                                                       const State &state)
    {
        std::span<const ProgramValueRef> arguments =
            state_tracker_.block_arguments(state);
        return builder_.make_block_edge(source, builder_.block_at(target),
                                        arguments);
    }

}  // namespace cl::jit
