#include "jit/instruction.h"

#include "jit/compilation_storage.h"
#include "runtime/fatal.h"

#include <array>
#include <cassert>

namespace cl::jit
{
    [[noreturn]] void InstructionEntry::fatal_poisoned_access()
    {
        fatal("attempted to access a poisoned JIT instruction");
    }

    const InstructionEntry &Instruction::entry() const
    {
        return storage_->instruction_entry(id_);
    }

    bool Instruction::is_poisoned() const { return entry().is_poisoned(); }

    InstructionKind Instruction::kind() const { return entry().kind(); }

    uint16_t Instruction::operand_count() const
    {
        return entry().operand_count();
    }

    bool Instruction::operands_are_indirect() const
    {
        return entry().operands_are_indirect();
    }

    Instruction::Slot Instruction::slot(size_t index) const
    {
        return entry().slot(index);
    }

    const Instruction::Slot *
    Instruction::indirect_attribute_words(size_t index, size_t width) const
    {
        const uint32_t offset = slot(IndirectAttributeSlot);
        return storage_->instruction_operands(offset, index + width).data() +
               index;
    }

    Instruction::Slot
    Instruction::attribute_word(uint8_t index,
                                const InstructionFamilyMetadata &metadata) const
    {
        assert(index != InstructionFamilyMetadata::NoAttributeSlot);
        if(metadata.attributes_are_indirect)
            return *indirect_attribute_words(index, 1);
        return slot(index);
    }

    EffectProfile Instruction::effects() const
    {
        auto native_effects = [](auto call) {
            const EffectProfile effects =
                to_effect_profile(call.target().effects);
            assert(has_all_effects(effects, decltype(call)::MustEffects));
            assert(has_all_effects(decltype(call)::MayEffects, effects));
            return effects;
        };
        switch(InstructionKind k = kind(); k)
        {
            case InstructionKind::NativeCall:
                return native_effects(as<NativeCallInstruction>());
            case InstructionKind::NativeCallWithRefMap:
                return native_effects(as<NativeCallWithRefMapInstruction>());
            case InstructionKind::NoSafepointCall:
                return native_effects(as<NoSafepointCallInstruction>());
            default:
                return instruction_kind_metadata(k).may_effects;
        }
    }

    ReferenceMapId Instruction::reference_map_id() const
    {
        const auto &metadata = instruction_kind_metadata(kind());
        return ReferenceMapId(
            attribute_word(metadata.reference_map_id_slot, metadata));
    }

    SideExitRegionId Instruction::side_exit_region() const
    {
        const auto &metadata = instruction_kind_metadata(kind());
        return SideExitRegionId(
            attribute_word(metadata.side_exit_region_slot, metadata));
    }

    ProgramValueRefRange Instruction::side_exit_arguments() const
    {
        const uint32_t first = side_exit_argument_start();
        assert(first != InstructionFamilyMetadata::NoSideExitArguments);
        return ProgramValueRefRange(*this, first, operand_count() - first);
    }

    Instruction::Slot Instruction::operand_word(size_t index) const
    {
        assert(index < operand_count());
        if(!operands_are_indirect())
        {
            return slot(index);
        }
        return storage_->instruction_operands(slot(IndirectOperandSlot),
                                              operand_count())[index];
    }

    namespace
    {
        InstructionFamilyMetadata make_instruction_family_metadata(
            IRLevelMask allowed_ir_levels, InstructionResultInfo result,
            EffectProfile must_effects, EffectProfile may_effects,
            uint32_t side_exit_argument_start, uint8_t side_exit_region_slot,
            uint8_t reference_map_id_slot, uint8_t fixed_operand_count,
            uint8_t attribute_count, uint8_t inline_slot_count,
            bool has_variadic_operands, bool operands_are_indirect,
            bool attributes_are_indirect)
        {
            assert(inline_slot_count <= Instruction::InlineSlotCount);
            assert(has_all_effects(may_effects, must_effects));
            assert((result.result_class == ResultClass::ProgramValue) ==
                   (result.definition_kind != ResultDefinitionKind::NoDef));
            assert(
                !has_all_effects(must_effects, EffectProfile::TerminateBlock) ||
                has_all_effects(must_effects, EffectProfile::ControlFlow));
            assert(
                !has_all_effects(may_effects, EffectProfile::TerminateBlock) ||
                has_all_effects(may_effects, EffectProfile::ControlFlow));
            assert((side_exit_region_slot !=
                    InstructionFamilyMetadata::NoAttributeSlot) ==
                   (side_exit_argument_start !=
                    InstructionFamilyMetadata::NoSideExitArguments));
            assert(side_exit_argument_start ==
                       InstructionFamilyMetadata::NoSideExitArguments ||
                   (has_variadic_operands &&
                    side_exit_argument_start == fixed_operand_count));
            return {allowed_ir_levels,
                    must_effects,
                    may_effects,
                    result.definition_kind,
                    side_exit_argument_start,
                    side_exit_region_slot,
                    reference_map_id_slot,
                    fixed_operand_count,
                    attribute_count,
                    inline_slot_count,
                    has_variadic_operands,
                    operands_are_indirect,
                    attributes_are_indirect};
        }

        InstructionFamilyMetadata
        metadata_for_family(InstructionFamilyKind family)
        {
            switch(family)
            {
#define CL_JIT_IR_LEVELS(set) IRLevelMask::set
#define CL_JIT_RESULT(result_class, representation, definition_kind)           \
    (InstructionResultInfo{ResultClass::result_class,                          \
                           ValueRepresentation::representation,                \
                           ResultDefinitionKind::definition_kind})
#define CL_JIT_EFFECT_BOUNDS(must_effects, may_effects)                        \
    (InstructionEffectBounds{EffectProfile::must_effects,                      \
                             EffectProfile::may_effects})
#define CL_JIT_EFFECT_BOUNDS_MAY_TWO(must_effects, may_first, may_second)      \
    (InstructionEffectBounds{EffectProfile::must_effects,                      \
                             EffectProfile::may_first |                        \
                                 EffectProfile::may_second})
#define CL_JIT_EFFECT_BOUNDS_MAY_THREE(must_effects, first, second, third)     \
    (InstructionEffectBounds{EffectProfile::must_effects,                      \
                             EffectProfile::first | EffectProfile::second |    \
                                 EffectProfile::third})
#define CL_JIT_EXACT_EFFECTS_TWO(first, second)                                \
    (InstructionEffectBounds{EffectProfile::first | EffectProfile::second,     \
                             EffectProfile::first | EffectProfile::second})
#define CL_JIT_EXACT_EFFECTS_THREE(first, second, third)                       \
    (InstructionEffectBounds{                                                  \
        EffectProfile::first | EffectProfile::second | EffectProfile::third,   \
        EffectProfile::first | EffectProfile::second | EffectProfile::third})
#define CL_JIT_COUNT_FIXED_OPERAND(...)                                        \
    (assert(!has_variadic_operands &&                                          \
            "fixed operands must precede the variadic range"),                 \
     ++fixed_operand_count);
#define CL_JIT_COUNT_VARIADIC_OPERAND(...)                                     \
    (assert(!has_variadic_operands &&                                          \
            "an instruction may have only one variadic range"),                \
     has_variadic_operands = true);
#define CL_JIT_COUNT_PROGRAM_VALUES(name, role)                                \
    CL_JIT_COUNT_PROGRAM_VALUES_##role(name)
#define CL_JIT_COUNT_PROGRAM_VALUES_Snapshot(name)                             \
    CL_JIT_COUNT_VARIADIC_OPERAND(name)
#define CL_JIT_COUNT_PROGRAM_VALUES_SideExit(name)                             \
    (assert(!has_variadic_operands &&                                          \
            "an instruction may have only one variadic range"),                \
     side_exit_argument_start = fixed_operand_count,                           \
     has_variadic_operands = true);
#define CL_JIT_COUNT_ATTRIBUTE(...) (++attribute_count);
#define CL_JIT_COUNT_ATTRIBUTE_WORDS(name, attribute_class)                    \
    attribute_word_count +=                                                    \
        sizeof(InstructionAttributeStorage_##attribute_class) /                \
        sizeof(Instruction::Slot);
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    case InstructionFamilyKind::name:                                          \
        {                                                                      \
            uint8_t fixed_operand_count = 0;                                   \
            uint8_t attribute_count = 0;                                       \
            uint8_t attribute_word_count = 0;                                  \
            uint8_t inline_slot_count = 0;                                     \
            bool has_variadic_operands = false;                                \
            uint32_t side_exit_argument_start =                                \
                InstructionFamilyMetadata::NoSideExitArguments;                \
            operands(CL_JIT_COUNT_FIXED_OPERAND,                               \
                     CL_JIT_COUNT_VARIADIC_OPERAND,                            \
                     CL_JIT_COUNT_PROGRAM_VALUES)                              \
                attributes(CL_JIT_COUNT_ATTRIBUTE) attributes(                 \
                    CL_JIT_COUNT_ATTRIBUTE_WORDS) bool operands_are_indirect = \
                    name##Instruction::OperandsAreIndirect;                    \
            inline_slot_count =                                                \
                operands_are_indirect                                          \
                    ? Instruction::InlineSlotCount                             \
                    : fixed_operand_count + attribute_word_count;              \
            return make_instruction_family_metadata(                           \
                ir_levels, result, (effects).must_effects,                     \
                (effects).may_effects, side_exit_argument_start,               \
                InstructionFamilyMetadata::side_exit_region_slot_for<          \
                    name##Instruction>(),                                      \
                InstructionFamilyMetadata::reference_map_id_slot_for<          \
                    name##Instruction>(),                                      \
                fixed_operand_count, attribute_count, inline_slot_count,       \
                has_variadic_operands, operands_are_indirect,                  \
                name##Instruction::AttributesAreIndirect);                     \
        }
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,      \
                              attributes, CL_JIT_SINGLETON_SUBKINDS)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
                case InstructionFamilyKind::Count:
                    break;
#undef CL_JIT_COUNT_ATTRIBUTE_WORDS
#undef CL_JIT_COUNT_ATTRIBUTE
#undef CL_JIT_COUNT_PROGRAM_VALUES_SideExit
#undef CL_JIT_COUNT_PROGRAM_VALUES_Snapshot
#undef CL_JIT_COUNT_PROGRAM_VALUES
#undef CL_JIT_COUNT_VARIADIC_OPERAND
#undef CL_JIT_COUNT_FIXED_OPERAND
#undef CL_JIT_EXACT_EFFECTS_THREE
#undef CL_JIT_EXACT_EFFECTS_TWO
#undef CL_JIT_EFFECT_BOUNDS_MAY_THREE
#undef CL_JIT_EFFECT_BOUNDS_MAY_TWO
#undef CL_JIT_EFFECT_BOUNDS
#undef CL_JIT_RESULT
#undef CL_JIT_IR_LEVELS
            }
            assert(false);
            return {};
        }

        const std::array<InstructionFamilyMetadata,
                         static_cast<size_t>(InstructionFamilyKind::Count)>
            family_metadata = {{
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    metadata_for_family(InstructionFamilyKind::name),
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    metadata_for_family(InstructionFamilyKind::name),
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
            }};
    }  // namespace

    const InstructionFamilyMetadata &
    instruction_family_metadata(InstructionFamilyKind family)
    {
        size_t index = static_cast<size_t>(family);
        assert(index < family_metadata.size());
        return family_metadata[index];
    }

    const InstructionFamilyMetadata &
    instruction_kind_metadata(InstructionKind kind)
    {
        assert(is_valid_instruction_kind(kind));
        return instruction_family_metadata(instruction_family_kind(kind));
    }

    TerminatorInstruction::BlockSuccessorEdges
    TerminatorInstruction::block_successor_edges() const
    {
        switch(instruction_.kind())
        {
            case InstructionKind::ConditionalBranch:
                {
                    auto branch =
                        instruction_.as<ConditionalBranchInstruction>();
                    return {branch.true_edge(), branch.false_edge()};
                }
            case InstructionKind::UnconditionalBranch:
                return {
                    instruction_.as<UnconditionalBranchInstruction>().edge()};
            case InstructionKind::Return:
            case InstructionKind::BareReturn:
            case InstructionKind::ExitToInterpreter:
            case InstructionKind::ResumeInInterpreter:
            case InstructionKind::ResumeInInterpreterWithSideExit:
                return {};
            default:
                break;
        }
        assert(false);
        return {};
    }

}  // namespace cl::jit
