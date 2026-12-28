#include "bytecode/bytecode_instruction.h"
#include "bytecode/bytecode_operands.h"
#include "bytecode/code_object.h"
#include <cassert>
#include <utility>

namespace cl
{
    const BytecodeOperand *BytecodeInstruction::cache_operand() const
    {
        int8_t idx = header_.info().cache_operand_index;
        if(idx < 0)
            return nullptr;

        assert(size_t(idx) < operands_.size());
        return &operands_[size_t(idx)];
    }

    template <typename Cache>
    const Cache *BytecodeInstruction::cache_at(
        BytecodeOperandKind expected_kind,
        const std::vector<Cache> InlineCacheTables::*table) const
    {
        if(!inline_cache_tables_)
            return nullptr;

        const BytecodeOperand *operand = cache_operand();
        if(!operand || operand->kind != expected_kind)
            return nullptr;

        const auto &caches = inline_cache_tables_->*table;
        assert(operand->value >= 0 && size_t(operand->value) < caches.size());
        return &caches[operand->value];
    }

    const AttributeReadInlineCache *
    BytecodeInstruction::attribute_read_cache() const
    {
        return cache_at(BytecodeOperandKind::AttributeReadCache,
                        &InlineCacheTables::attribute_read_caches);
    }

    const AttributeMutationInlineCache *
    BytecodeInstruction::attribute_mutation_cache() const
    {
        return cache_at(BytecodeOperandKind::AttributeMutationCache,
                        &InlineCacheTables::attribute_mutation_caches);
    }

    const ModuleGlobalReadInlineCache *
    BytecodeInstruction::module_global_read_cache() const
    {
        return cache_at(BytecodeOperandKind::ModuleGlobalReadCache,
                        &InlineCacheTables::module_global_read_caches);
    }

    const ModuleGlobalMutationInlineCache *
    BytecodeInstruction::module_global_mutation_cache() const
    {
        return cache_at(BytecodeOperandKind::ModuleGlobalMutationCache,
                        &InlineCacheTables::module_global_mutation_caches);
    }

    const FunctionCallInlineCache *
    BytecodeInstruction::function_call_cache() const
    {
        return cache_at(BytecodeOperandKind::FunctionCallCache,
                        &InlineCacheTables::function_call_caches);
    }

    const KeywordCallInlineCache *
    BytecodeInstruction::keyword_call_cache() const
    {
        return cache_at(BytecodeOperandKind::KeywordCallCache,
                        &InlineCacheTables::keyword_call_caches);
    }

    const ExpandedCallInlineCache *
    BytecodeInstruction::expanded_call_cache() const
    {
        return cache_at(BytecodeOperandKind::ExpandedCallCache,
                        &InlineCacheTables::expanded_call_caches);
    }

    const OperatorInlineCache *BytecodeInstruction::operator_cache() const
    {
        return cache_at(BytecodeOperandKind::OperatorCache,
                        &InlineCacheTables::operator_caches);
    }

    static BytecodeValueLocation
    register_location(const CodeObject &code_object,
                      RegisterIndex register_index)
    {
        return BytecodeValueLocation::stack_slot(
            code_object.frame_offset_for_register(register_index));
    }

    class BytecodeInstruction::EffectsBuilder
    {
    public:
        EffectsBuilder(const CodeObject &_code_object,
                       BytecodeInstruction &_instruction)
            : code_object(_code_object), instruction(_instruction)
        {
        }

        int64_t operand(size_t idx) const
        {
            assert(idx < instruction.operands_.size());
            return instruction.operands_[idx].value;
        }

        void source_accumulator()
        {
            instruction.sources_.push_back(
                BytecodeValueLocation::accumulator());
        }

        void destination_accumulator()
        {
            instruction.destinations_.push_back(
                BytecodeValueLocation::accumulator());
        }

        void source_register(size_t operand_idx, int64_t count = 1)
        {
            add_registers(instruction.sources_, register_index(operand_idx),
                          count);
        }

        void destination_register(size_t operand_idx, uint32_t count = 1)
        {
            add_registers(instruction.destinations_,
                          register_index(operand_idx), count);
        }

        void source_parameters(uint32_t count)
        {
            add_registers(instruction.sources_, 0, count);
        }

        void destination_ordinary_slots([[maybe_unused]] int64_t count)
        {
            // Padding and continuation storage have no logical registers.
            assert(count == code_object.get_interpreter_below_fp_slots());
            add_registers(instruction.destinations_,
                          int32_t(code_object.get_padded_n_parameters()) +
                              FrameHeaderSize,
                          code_object.n_locals + code_object.n_temporaries);
        }

        void source_locals(uint32_t count)
        {
            RegisterIndex first_local =
                int32_t(code_object.get_padded_n_parameters()) +
                FrameHeaderSize;
            add_registers(instruction.sources_, first_local, count);
        }

        void destination_locals(uint32_t count)
        {
            add_registers(instruction.destinations_,
                          int32_t(code_object.get_padded_n_parameters()) +
                              FrameHeaderSize,
                          count);
        }

    private:
        RegisterIndex register_index(size_t idx) const
        {
            assert(idx < instruction.operands_.size());
            assert(instruction.operands_[idx].kind ==
                   BytecodeOperandKind::Register);
            assert(std::in_range<RegisterIndex>(operand(idx)));
            return RegisterIndex(operand(idx));
        }

        void add_registers(std::vector<BytecodeValueLocation> &locations,
                           RegisterIndex first_register, int64_t count)
        {
            assert(first_register >= 0 && count >= 0 &&
                   count <= INT32_MAX - first_register);
            for(RegisterIndex offset = 0; offset < count; ++offset)
            {
                locations.push_back(
                    register_location(code_object, first_register + offset));
            }
        }

        const CodeObject &code_object;
        BytecodeInstruction &instruction;
    };

    static uint32_t call_arity(Bytecode opcode, Bytecode first_opcode)
    {
        return uint32_t(opcode) - uint32_t(first_opcode);
    }

    void
    BytecodeInstruction::decode_value_effects(const CodeObject &code_object,
                                              BytecodeInstruction &instruction)
    {
        EffectsBuilder effects(code_object, instruction);
        Bytecode opcode = instruction.semantic_opcode();

        if(opcode >= Bytecode::CallIntrinsic0 &&
           opcode <= Bytecode::CallIntrinsic7)
        {
            effects.source_parameters(
                call_arity(opcode, Bytecode::CallIntrinsic0));
            effects.destination_accumulator();
            return;
        }
        if(opcode >= Bytecode::CallExtension0 &&
           opcode <= Bytecode::CallExtension7)
        {
            effects.source_parameters(
                call_arity(opcode, Bytecode::CallExtension0));
            effects.destination_accumulator();
            return;
        }
        if(opcode >= Bytecode::CallSpecialMethod0 &&
           opcode <= Bytecode::CallSpecialMethod3)
        {
            effects.source_register(
                0, call_arity(opcode, Bytecode::CallSpecialMethod0) + 1);
            effects.destination_accumulator();
            return;
        }

        switch(opcode)
        {
            case Bytecode::Enter:
                effects.destination_ordinary_slots(effects.operand(0));
                break;

            case Bytecode::LdaConstant:
            case Bytecode::LdaSmi:
            case Bytecode::LdaTrue:
            case Bytecode::LdaFalse:
            case Bytecode::LdaNone:
            case Bytecode::LdaGlobal:
            case Bytecode::LdaActiveException:
            case Bytecode::CreateFunction:
            case Bytecode::CreateInstanceKnownClass:
            case Bytecode::CreateListKnownClass:
            case Bytecode::CreateExceptionKnownClass:
            case Bytecode::CreateStopIterationKnownClass:
                effects.destination_accumulator();
                break;

            case Bytecode::BuildClass:
                effects.source_parameters(
                    code_object.function_signature.n_parameters);
                effects.source_locals(code_object.n_locals);
                effects.destination_accumulator();
                break;

            case Bytecode::Ldar:
            case Bytecode::LoadLocalChecked:
            case Bytecode::LoadCellChecked:
                effects.source_register(0);
                effects.destination_accumulator();
                break;

            case Bytecode::CreateOSError:
            case Bytecode::ToExactTuple:
            case Bytecode::ToExactList:
                effects.source_register(0);
                effects.destination_accumulator();
                break;

            case Bytecode::BuildCallKeywords:
                effects.source_register(0);
                effects.source_accumulator();
                effects.destination_register(1);
                effects.destination_accumulator();
                break;
            case Bytecode::MergeCallKeywords:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;
            case Bytecode::AddCallKeyword:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_register(3);
                effects.destination_accumulator();
                break;
            case Bytecode::DictNextEntry:
                effects.source_register(0);
                effects.source_register(1);
                effects.destination_register(1);
                effects.destination_register(2, 3);
                effects.destination_accumulator();
                break;
            case Bytecode::ListExtend:
                effects.source_register(0);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::ListAppend:
                effects.source_register(0);
                effects.source_accumulator();
                break;

            case Bytecode::ListToTuple:
                effects.source_register(0);
                effects.destination_register(0);
                break;

            case Bytecode::Star:
                effects.source_accumulator();
                effects.destination_register(0);
                break;

            case Bytecode::Mov:
                effects.source_register(1);
                effects.destination_register(0);
                break;

            case Bytecode::MovSmi:
                effects.destination_register(0);
                break;

            case Bytecode::LdaGlobalTo:
                effects.destination_register(2);
                break;

            case Bytecode::StaGlobal:
                effects.source_accumulator();
                break;

            case Bytecode::DelLocal:
            case Bytecode::MakeCell:
                effects.source_register(0);
                effects.destination_register(0);
                break;

            case Bytecode::DelCell:
                effects.source_register(0);
                break;

            case Bytecode::LoadMethod:
                effects.source_register(0);
                effects.destination_register(3, 2);
                effects.destination_accumulator();
                break;

            case Bytecode::FinishLoadMethod:
                effects.source_accumulator();
                effects.destination_register(0, 2);
                break;

            case Bytecode::LoadAttr:
                effects.source_register(0);
                effects.destination_accumulator();
                break;

            case Bytecode::StoreAttr:
            case Bytecode::StoreCell:
                effects.source_register(0);
                effects.source_accumulator();
                break;

            case Bytecode::DelAttr:
                effects.source_register(0);
                break;

            case Bytecode::GetItem:
            case Bytecode::DelItem:
                effects.source_register(0);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::GetItemFrom:
                effects.source_register(0);
                effects.source_register(1);
                effects.destination_accumulator();
                break;

            case Bytecode::SetItem:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::Add:
            case Bytecode::InPlaceAdd:
            case Bytecode::Sub:
            case Bytecode::InPlaceSub:
            case Bytecode::Mul:
            case Bytecode::InPlaceMul:
            case Bytecode::MatMul:
            case Bytecode::InPlaceMatMul:
            case Bytecode::TrueDiv:
            case Bytecode::InPlaceTrueDiv:
            case Bytecode::FloorDiv:
            case Bytecode::InPlaceFloorDiv:
            case Bytecode::BinaryPow:
            case Bytecode::InPlaceBinaryPow:
            case Bytecode::LShift:
            case Bytecode::InPlaceLShift:
            case Bytecode::RShift:
            case Bytecode::InPlaceRShift:
            case Bytecode::Mod:
            case Bytecode::InPlaceMod:
            case Bytecode::Or:
            case Bytecode::InPlaceOr:
            case Bytecode::And:
            case Bytecode::InPlaceAnd:
            case Bytecode::Xor:
            case Bytecode::InPlaceXor:
            case Bytecode::TestEqual:
            case Bytecode::TestNotEqual:
            case Bytecode::TestLess:
            case Bytecode::TestLessEqual:
            case Bytecode::TestGreater:
            case Bytecode::TestGreaterEqual:
            case Bytecode::TestIs:
            case Bytecode::TestIsNot:
            case Bytecode::Contains:
                effects.source_register(0);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::TernaryPow:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::AddSmi:
            case Bytecode::InPlaceAddSmi:
            case Bytecode::SubSmi:
            case Bytecode::InPlaceSubSmi:
            case Bytecode::MulSmi:
            case Bytecode::InPlaceMulSmi:
            case Bytecode::FloorDivSmi:
            case Bytecode::InPlaceFloorDivSmi:
            case Bytecode::BinaryPowSmi:
            case Bytecode::InPlaceBinaryPowSmi:
            case Bytecode::LShiftSmi:
            case Bytecode::InPlaceLShiftSmi:
            case Bytecode::RShiftSmi:
            case Bytecode::InPlaceRShiftSmi:
            case Bytecode::ModSmi:
            case Bytecode::InPlaceModSmi:
            case Bytecode::OrSmi:
            case Bytecode::InPlaceOrSmi:
            case Bytecode::AndSmi:
            case Bytecode::InPlaceAndSmi:
            case Bytecode::XorSmi:
            case Bytecode::InPlaceXorSmi:
            case Bytecode::ToBool:
            case Bytecode::FinishTruthiness:
            case Bytecode::FinishTruthinessNot:
            case Bytecode::FinishJumpIfTrue:
            case Bytecode::FinishJumpIfFalse:
            case Bytecode::ToBoolNot:
            case Bytecode::Neg:
            case Bytecode::Pos:
            case Bytecode::Sqrt:
            case Bytecode::Invert:
            case Bytecode::CanonicalizeHash:
            case Bytecode::IsInstanceOfKnownClass:
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::CheckOperatorNotImplemented:
            case Bytecode::CheckTernaryOperatorNotImplemented:
            case Bytecode::CheckInitReturnedNone:
                effects.source_accumulator();
                break;

            case Bytecode::DictPromoteStringKeyed:
            case Bytecode::DictResizeForInsert:
                effects.source_register(0);
                break;

            case Bytecode::DictTryStringKeyedInsertIfAbsent:
            case Bytecode::DictTryStringKeyedSetDefault:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_register(2);
                effects.destination_register(3);
                effects.destination_accumulator();
                break;

            case Bytecode::DictTryStringKeyedPop:
                effects.source_register(0);
                effects.source_register(1);
                effects.destination_register(2);
                effects.destination_accumulator();
                break;

            case Bytecode::DictProbeStart:
                effects.source_register(0);
                effects.source_accumulator();
                effects.destination_register(1);
                effects.destination_register(2);
                break;

            case Bytecode::DictProbeForLookup:
            case Bytecode::DictProbeForInsert:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::DictProbeAdvance:
            case Bytecode::DictEntryKey:
            case Bytecode::DictEntryValue:
                effects.source_register(0);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::DictEntryStillMatches:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_register(2);
                effects.source_register(3);
                effects.source_register(4);
                effects.destination_accumulator();
                break;

            case Bytecode::DictInsertNew:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_register(2);
                effects.source_register(3);
                effects.source_register(4);
                effects.source_register(5);
                effects.destination_accumulator();
                break;

            case Bytecode::DictOverwriteEntry:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_register(2);
                effects.destination_accumulator();
                break;

            case Bytecode::DictDeleteEntry:
                effects.source_register(0);
                effects.source_register(1);
                effects.destination_accumulator();
                break;

            case Bytecode::CallMethodPositional:
                effects.source_register(0, effects.operand(1) + 2);
                effects.destination_accumulator();
                break;

            case Bytecode::CallMethodKeyword:
                effects.source_register(0, effects.operand(1) + 2);
                if(effects.operand(3) != 0)
                {
                    effects.source_register(2, effects.operand(3));
                }
                effects.destination_accumulator();
                break;

            case Bytecode::CallPositional:
                effects.source_register(0);
                if(effects.operand(2) != 0)
                {
                    effects.source_register(1, effects.operand(2));
                }
                effects.destination_accumulator();
                break;

            case Bytecode::CallMethodExpanded:
                effects.source_register(0, 2);
                effects.source_register(1, 2);
                effects.destination_accumulator();
                break;

            case Bytecode::CallExpanded:
                effects.source_register(0);
                effects.source_register(1, 2);
                effects.destination_accumulator();
                break;

            case Bytecode::CallKeyword:
                effects.source_register(0);
                if(effects.operand(2) != 0)
                {
                    effects.source_register(1, effects.operand(2));
                }
                if(effects.operand(4) != 0)
                {
                    effects.source_register(3, effects.operand(4));
                }
                effects.destination_accumulator();
                break;

            case Bytecode::CallRuntimeIntrinsic0:
                if(RuntimeIntrinsic0(effects.operand(0)) ==
                   RuntimeIntrinsic0::ImportStar)
                {
                    effects.source_accumulator();
                }
                effects.destination_accumulator();
                break;

            case Bytecode::CallCodeObject:
                effects.source_accumulator();
                if(effects.operand(2) != 0)
                {
                    effects.source_register(1, effects.operand(2));
                }
                effects.destination_accumulator();
                break;

            case Bytecode::ImportName:
            case Bytecode::ImportFrom:
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::ForIter:
                effects.source_register(0);
                effects.destination_accumulator();
                break;

            case Bytecode::ForPrepRange1:
                effects.source_register(0, 2);
                effects.destination_register(0, 2);
                break;
            case Bytecode::ForPrepRange2:
                effects.source_register(0, 3);
                effects.destination_register(0, 3);
                break;
            case Bytecode::ForPrepRange3:
                effects.source_register(0, 4);
                effects.destination_register(0, 4);
                break;

            case Bytecode::ForIterRange1:
                effects.source_register(0, 2);
                effects.destination_register(0);
                effects.destination_accumulator();
                break;
            case Bytecode::ForIterRangeStep:
                effects.source_register(0, 3);
                effects.destination_register(0);
                effects.destination_accumulator();
                break;

            case Bytecode::CreateDict:
                if(effects.operand(1) != 0)
                {
                    effects.source_register(0, effects.operand(1) * 2);
                }
                effects.destination_accumulator();
                break;
            case Bytecode::CreateList:
            case Bytecode::CreateTuple:
                if(effects.operand(1) != 0)
                {
                    effects.source_register(0, effects.operand(1));
                }
                effects.destination_accumulator();
                break;

            case Bytecode::CreateBinarySlice:
                effects.source_register(0);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;
            case Bytecode::CreateTernarySlice:
                effects.source_register(0);
                effects.source_register(1);
                effects.source_accumulator();
                effects.destination_accumulator();
                break;

            case Bytecode::CreateFunctionWithDefaults:
            case Bytecode::CreateFunctionWithClosure:
                effects.source_register(1);
                effects.destination_accumulator();
                break;

            case Bytecode::CreateFunctionWithDefaultsAndClosure:
                effects.source_register(1);
                effects.source_register(2);
                effects.destination_accumulator();
                break;

            case Bytecode::CopyFreeVars:
                effects.source_accumulator();
                effects.destination_locals(code_object.n_freevars);
                break;

            case Bytecode::CreateClass:
                effects.source_register(1, ClassBodyParameterCount);
                effects.destination_accumulator();
                break;

            case Bytecode::RaiseAssertionErrorWithMessage:
            case Bytecode::RaiseUnwind:
                effects.source_accumulator();
                break;
            case Bytecode::RaiseUnwindWithContext:
                effects.source_accumulator();
                effects.source_register(0);
                break;

            case Bytecode::JumpIfTrue:
            case Bytecode::LoopJumpIfTrue:
            case Bytecode::JumpIfFalse:
            case Bytecode::LoopJumpIfFalse:
            case Bytecode::JumpIfEqualSmi:
            case Bytecode::Return:
            case Bytecode::ReturnOrRaiseException:
            case Bytecode::ReturnToNative:
            case Bytecode::ActiveExceptionIsInstance:
                effects.source_accumulator();
                if(opcode == Bytecode::ActiveExceptionIsInstance)
                {
                    effects.destination_accumulator();
                }
                break;

            case Bytecode::DrainActiveExceptionInto:
                effects.destination_register(0);
                break;

            case Bytecode::DelGlobal:
            case Bytecode::Nop:
            case Bytecode::RaiseAssertionError:
            case Bytecode::RaiseBare:
            case Bytecode::ClearActiveException:
            case Bytecode::ReturnExceptionMarkerToNative:
            case Bytecode::ReraiseActiveException:
            case Bytecode::Jump:
            case Bytecode::LoopJump:
                break;

            case Bytecode::Ldar0:
            case Bytecode::Ldar1:
            case Bytecode::Ldar2:
            case Bytecode::Ldar3:
            case Bytecode::Ldar4:
            case Bytecode::Ldar5:
            case Bytecode::Ldar6:
            case Bytecode::Ldar7:
            case Bytecode::Ldar8:
            case Bytecode::Ldar9:
            case Bytecode::Ldar10:
            case Bytecode::Ldar11:
            case Bytecode::Ldar12:
            case Bytecode::Ldar13:
            case Bytecode::Ldar14:
            case Bytecode::Ldar15:
            case Bytecode::Star0:
            case Bytecode::Star1:
            case Bytecode::Star2:
            case Bytecode::Star3:
            case Bytecode::Star4:
            case Bytecode::Star5:
            case Bytecode::Star6:
            case Bytecode::Star7:
            case Bytecode::Star8:
            case Bytecode::Star9:
            case Bytecode::Star10:
            case Bytecode::Star11:
            case Bytecode::Star12:
            case Bytecode::Star13:
            case Bytecode::Star14:
            case Bytecode::Star15:
            case Bytecode::CallSpecialMethod0:
            case Bytecode::CallSpecialMethod1:
            case Bytecode::CallSpecialMethod2:
            case Bytecode::CallSpecialMethod3:
            case Bytecode::CallIntrinsic0:
            case Bytecode::CallIntrinsic1:
            case Bytecode::CallIntrinsic2:
            case Bytecode::CallIntrinsic3:
            case Bytecode::CallIntrinsic4:
            case Bytecode::CallIntrinsic5:
            case Bytecode::CallIntrinsic6:
            case Bytecode::CallIntrinsic7:
            case Bytecode::CallExtension0:
            case Bytecode::CallExtension1:
            case Bytecode::CallExtension2:
            case Bytecode::CallExtension3:
            case Bytecode::CallExtension4:
            case Bytecode::CallExtension5:
            case Bytecode::CallExtension6:
            case Bytecode::CallExtension7:
            case Bytecode::Wide16:
            case Bytecode::Wide32:
            case Bytecode::Invalid:
                assert(false && "unreachable semantic opcode");
                break;
        }
    }

    BytecodeInstruction decode_instruction(const CodeObject &code_object,
                                           uint32_t pc_offset)
    {
        BytecodeInstruction instruction;
        instruction.pc_offset_ = pc_offset;
        instruction.header_ =
            read_instruction_header(code_object.code, pc_offset);
        Bytecode opcode = instruction.encoded_opcode();
        instruction.semantic_opcode_ = opcode;

        const auto &layout = instruction.header_.layout();
        instruction.next_pc_offset_ = pc_offset + layout.length();
        if(layout.continuation_offset)
            instruction.continuation_pc_offset_ =
                pc_offset + layout.continuation_offset;

        const uint8_t *pc = code_object.code.data() + pc_offset;
        for(size_t idx = 0; idx < layout.operand_count; ++idx)
        {
            const auto &field = layout.operand(idx);
            int64_t value = read_operand(pc, field);
            if(field.kind == BytecodeOperandKind::Register)
            {
                value = code_object.register_for_frame_offset(int32_t(value));
            }
            else if(field.kind == BytecodeOperandKind::RelativeJumpI16)
            {
                assert(!instruction.jump_target_pc_offset_.has_value());
                instruction.jump_target_pc_offset_ = jump_target_offset(
                    instruction.next_pc_offset_, int32_t(value),
                    uint32_t(code_object.size()));
            }
            instruction.operands_.push_back({field.kind, value});
        }

        if(opcode >= Bytecode::Ldar0 && opcode <= Bytecode::Ldar15)
        {
            int32_t fast_index = int32_t(opcode) - int32_t(Bytecode::Ldar0);
            instruction.semantic_opcode_ = Bytecode::Ldar;
            instruction.operands_.push_back(
                {BytecodeOperandKind::Register,
                 code_object.register_for_frame_offset(-fast_index - 1)});
        }
        else if(opcode >= Bytecode::Star0 && opcode <= Bytecode::Star15)
        {
            int32_t fast_index = int32_t(opcode) - int32_t(Bytecode::Star0);
            instruction.semantic_opcode_ = Bytecode::Star;
            instruction.operands_.push_back(
                {BytecodeOperandKind::Register,
                 code_object.register_for_frame_offset(-fast_index - 1)});
        }

        BytecodeInstruction::decode_value_effects(code_object, instruction);
        return instruction;
    }

}  // namespace cl
