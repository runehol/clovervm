#ifndef CL_JIT_INSTRUCTION_H
#define CL_JIT_INSTRUCTION_H

#include "jit/instruction_id.h"
#include "jit/reference_map.h"
#include "jit/resolved_location.h"
#include "jit/side_exit_region_id.h"
#include "jit/tagged_value_facts.h"
#include "object_model/value.h"
#include "runtime/trusted_handler.h"

#include <absl/container/inlined_vector.h>
#include <span>

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

namespace cl
{
    class Shape;
    class ValidityCell;
}  // namespace cl

namespace cl::jit
{
    class BlockEdge;
    class CompilationStorage;
    class GraphRewriter;
    class JitCodeObject;
    class ProgramValueRefRange;

    struct NativeCallTarget
    {
        TrustedHandlerTarget function;
        TrustedHandlerEffects effects;

        bool operator==(const NativeCallTarget &) const = default;
    };

    struct InstructionOperandAllocation
    {
        uint32_t offset;
        std::span<uint32_t> words;
    };

    InstructionOperandAllocation
    allocate_instruction_operands(CompilationStorage &storage, size_t count);
    uint32_t store_instruction_value_attribute(CompilationStorage &storage,
                                               Value value);
    Value load_instruction_value_attribute(const CompilationStorage &storage,
                                           uint32_t index);
    uint32_t
    store_instruction_heap_object_attribute(CompilationStorage &storage,
                                            HeapObject *object);
    HeapObject *
    load_instruction_heap_object_attribute(const CompilationStorage &storage,
                                           uint32_t index);
    uint32_t
    store_instruction_native_call_target_attribute(CompilationStorage &storage,
                                                   NativeCallTarget target);
    NativeCallTarget load_instruction_native_call_target_attribute(
        const CompilationStorage &storage, uint32_t index);

    enum class ResultClass : uint8_t
    {
        None,
        ProgramValue,
        Snapshot,
        Count,
    };

    enum class OperandClass : uint8_t
    {
        ProgramValue = static_cast<uint8_t>(ResultClass::ProgramValue),
        Snapshot = static_cast<uint8_t>(ResultClass::Snapshot),
    };

    enum class ValueRepresentation : uint8_t
    {
        None,
        TaggedValue,
        F64,
        Pointer,
        Count,
    };

    enum class ValueRepresentationRequirement : uint8_t
    {
        Any,
        TaggedValue,
        F64,
        Pointer,
    };

    constexpr bool
    representation_matches(ValueRepresentationRequirement requirement,
                           ValueRepresentation representation)
    {
        switch(requirement)
        {
            case ValueRepresentationRequirement::Any:
                return representation != ValueRepresentation::None &&
                       representation != ValueRepresentation::Count;
            case ValueRepresentationRequirement::TaggedValue:
                return representation == ValueRepresentation::TaggedValue;
            case ValueRepresentationRequirement::F64:
                return representation == ValueRepresentation::F64;
            case ValueRepresentationRequirement::Pointer:
                return representation == ValueRepresentation::Pointer;
        }
        return false;
    }

    template <OperandClass Class, ValueRepresentation Representation>
    consteval ValueRepresentationRequirement
    operand_representation_requirement()
    {
        if constexpr(Class == OperandClass::Snapshot)
        {
            static_assert(Representation == ValueRepresentation::None);
            return ValueRepresentationRequirement::Any;
        }
        else
        {
            static_assert(Representation != ValueRepresentation::None);
            static_assert(Representation != ValueRepresentation::Count);
            switch(Representation)
            {
                case ValueRepresentation::TaggedValue:
                    return ValueRepresentationRequirement::TaggedValue;
                case ValueRepresentation::F64:
                    return ValueRepresentationRequirement::F64;
                case ValueRepresentation::Pointer:
                    return ValueRepresentationRequirement::Pointer;
                case ValueRepresentation::None:
                case ValueRepresentation::Count:
                    break;
            }
        }
    }

    // The low byte belongs to the runtime. JIT-only effects use the high byte.
    enum class EffectProfile : uint16_t
    {
        None = uint16_t(TrustedHandlerEffects::None),
        Allocate = uint16_t(TrustedHandlerEffects::Allocate),
        MutateExistingObjects =
            uint16_t(TrustedHandlerEffects::MutateExistingObjects),
        MayRaise = uint16_t(TrustedHandlerEffects::MayRaise),
        CallPython = uint16_t(TrustedHandlerEffects::CallPython),
        MayEnterSafepoint = uint16_t(TrustedHandlerEffects::MayEnterSafepoint),

        SideExit = 1 << 8,
        ControlFlow = 1 << 9,
        TerminateBlock = 1 << 10,
        MachineState = 1 << 11,
    };

    constexpr EffectProfile to_effect_profile(TrustedHandlerEffects effects)
    {
        return static_cast<EffectProfile>(effects);
    }

    constexpr EffectProfile operator|(EffectProfile lhs, EffectProfile rhs)
    {
        return static_cast<EffectProfile>(static_cast<uint16_t>(lhs) |
                                          static_cast<uint16_t>(rhs));
    }

    constexpr EffectProfile operator&(EffectProfile lhs, EffectProfile rhs)
    {
        return static_cast<EffectProfile>(static_cast<uint16_t>(lhs) &
                                          static_cast<uint16_t>(rhs));
    }

    constexpr bool has_all_effects(EffectProfile profile, EffectProfile mask)
    {
        return (profile & mask) == mask;
    }

    constexpr bool has_any_effects(EffectProfile profile, EffectProfile mask)
    {
        return (profile & mask) != EffectProfile::None;
    }

    enum class IRLevel : uint8_t
    {
        Semantic = 1 << 0,
        Core = 1 << 1,
        MachineSSA = 1 << 2,
        Transition = 1 << 3,
        Machine = 1 << 4,
    };

    enum class IRLevelMask : uint8_t
    {
        None = 0,
        Semantic = static_cast<uint8_t>(IRLevel::Semantic),
        Core = static_cast<uint8_t>(IRLevel::Core),
        MachineSSA = static_cast<uint8_t>(IRLevel::MachineSSA),
        Transition = static_cast<uint8_t>(IRLevel::Transition),
        Machine = static_cast<uint8_t>(IRLevel::Machine),
        MachineSSAMachine = static_cast<uint8_t>(IRLevel::MachineSSA) |
            static_cast<uint8_t>(IRLevel::Machine),
        SemanticCore = static_cast<uint8_t>(IRLevel::Semantic) |
            static_cast<uint8_t>(IRLevel::Core),
        CoreMachineSSAMachine = static_cast<uint8_t>(IRLevel::Machine) |
            static_cast<uint8_t>(IRLevel::Core) |
            static_cast<uint8_t>(IRLevel::MachineSSA),
        CoreTransition = static_cast<uint8_t>(IRLevel::Core) |
            static_cast<uint8_t>(IRLevel::Transition),
        CoreMachineSSAMachineTransition =
                static_cast<uint8_t>(IRLevel::Machine) |
            static_cast<uint8_t>(IRLevel::Core) |
            static_cast<uint8_t>(IRLevel::MachineSSA) |
            static_cast<uint8_t>(IRLevel::Transition),
        SemanticCoreMachineSSATransition =
                static_cast<uint8_t>(IRLevel::Semantic) |
            static_cast<uint8_t>(IRLevel::Core) |
            static_cast<uint8_t>(IRLevel::MachineSSA) |
            static_cast<uint8_t>(IRLevel::Transition),
    };

    constexpr IRLevelMask operator|(IRLevelMask lhs, IRLevelMask rhs)
    {
        return static_cast<IRLevelMask>(static_cast<uint8_t>(lhs) |
                                        static_cast<uint8_t>(rhs));
    }

    constexpr IRLevelMask ir_level_mask(IRLevel level)
    {
        return static_cast<IRLevelMask>(level);
    }

    enum class ResultDefinitionKind : uint8_t
    {
        NoDef,
        Def,
        ForwardingDef,
    };

    struct InstructionResultInfo
    {
        ResultClass result_class;
        ValueRepresentation representation;
        ResultDefinitionKind definition_kind;
    };

    struct InstructionEffectBounds
    {
        EffectProfile must_effects;
        EffectProfile may_effects;
    };

    enum class InstructionFamilyKind : uint8_t
    {
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    name,
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    name,
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
        Count,
    };

#define CL_JIT_RESULT(result_class, representation, definition_kind)           \
    InstructionResultInfo                                                      \
    {                                                                          \
        ResultClass::result_class, ValueRepresentation::representation,        \
            ResultDefinitionKind::definition_kind                              \
    }
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    inline constexpr InstructionResultInfo name##InstructionResult = result;
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    inline constexpr InstructionResultInfo name##InstructionResult = result;
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_RESULT

#define CL_JIT_DECLARE_SUBKIND_INDEX(subkind, family, ...) subkind,
#define CL_JIT_COUNT_SUBKIND(subkind, family, ...) +1
    namespace detail
    {
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    enum class name##SubkindIndex : uint8_t{                                   \
        subkinds(CL_JIT_DECLARE_SUBKIND_INDEX, name)};                         \
    static_assert(0 subkinds(CL_JIT_COUNT_SUBKIND, name) <= 16);
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,      \
                              attributes, CL_JIT_SINGLETON_SUBKINDS)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_COUNT_SUBKIND
#undef CL_JIT_DECLARE_SUBKIND_INDEX
    }  // namespace detail

    static constexpr uint16_t InstructionFamilyMask = 0x00ff;
    static constexpr uint16_t InstructionSubkindMask = 0x0f00;
    static constexpr uint16_t InstructionRepresentationMask = 0x3000;
    static constexpr uint16_t InstructionResultClassMask = 0xc000;
    static constexpr unsigned InstructionSubkindShift = 8;
    static constexpr unsigned InstructionRepresentationShift = 12;
    static constexpr unsigned InstructionResultClassShift = 14;
    static constexpr uint8_t ReservedInstructionFamily = UINT8_MAX;

    static_assert(static_cast<uint16_t>(ResultClass::Count) <= 4);
    static_assert(static_cast<uint16_t>(ValueRepresentation::Count) <= 4);
    static_assert(static_cast<uint16_t>(InstructionFamilyKind::Count) <=
                  ReservedInstructionFamily);
    static_assert((InstructionFamilyMask & InstructionSubkindMask) == 0);
    static_assert((InstructionFamilyMask & InstructionRepresentationMask) == 0);
    static_assert((InstructionFamilyMask & InstructionResultClassMask) == 0);
    static_assert((InstructionSubkindMask & InstructionRepresentationMask) ==
                  0);
    static_assert((InstructionSubkindMask & InstructionResultClassMask) == 0);
    static_assert((InstructionRepresentationMask &
                   InstructionResultClassMask) == 0);
    static_assert((InstructionFamilyMask | InstructionSubkindMask |
                   InstructionRepresentationMask |
                   InstructionResultClassMask) == UINT16_MAX);

    constexpr uint16_t
    encode_instruction_kind(InstructionFamilyKind family, uint8_t subkind,
                            ResultClass result_class,
                            ValueRepresentation representation)
    {
        assert(subkind < 16);
        return static_cast<uint16_t>(family) |
               (static_cast<uint16_t>(subkind) << InstructionSubkindShift) |
               (static_cast<uint16_t>(representation)
                << InstructionRepresentationShift) |
               (static_cast<uint16_t>(result_class)
                << InstructionResultClassShift);
    }

    enum class InstructionKind : uint16_t
    {
#define CL_JIT_DECLARE_INSTRUCTION_KIND(subkind, family, ...)                  \
    subkind = encode_instruction_kind(                                         \
        InstructionFamilyKind::family,                                         \
        static_cast<uint8_t>(detail::family##SubkindIndex::subkind),           \
        family##InstructionResult.result_class,                                \
        family##InstructionResult.representation),
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    subkinds(CL_JIT_DECLARE_INSTRUCTION_KIND, name)
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,      \
                              attributes, CL_JIT_SINGLETON_SUBKINDS)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_DECLARE_INSTRUCTION_KIND
    };

#define CL_JIT_DECLARE_MIRRORED_SUBKIND(subkind, family, ...)                  \
    subkind = static_cast<uint16_t>(InstructionKind::subkind),
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    enum class name##Subkind : uint16_t{                                       \
        subkinds(CL_JIT_DECLARE_MIRRORED_SUBKIND, name)};
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,      \
                              attributes, CL_JIT_SINGLETON_SUBKINDS)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_DECLARE_MIRRORED_SUBKIND

    // clang-format off
#define CL_JIT_LEVEL_KIND_JOIN_INNER(first, second) first##second
#define CL_JIT_LEVEL_KIND_JOIN(first, second)                                 \
    CL_JIT_LEVEL_KIND_JOIN_INNER(first, second)
#define CL_JIT_IR_LEVEL_MEMBERS(set, callback, name)                          \
    CL_JIT_LEVEL_KIND_JOIN(CL_JIT_IR_LEVEL_MEMBERS_, set)(callback, name)
#define CL_JIT_IR_LEVEL_MEMBERS_Semantic(callback, name)                      \
    callback(name, Semantic)
#define CL_JIT_IR_LEVEL_MEMBERS_Core(callback, name)                          \
    callback(name, Core)
#define CL_JIT_IR_LEVEL_MEMBERS_MachineSSA(callback, name)                     \
    callback(name, MachineSSA)
#define CL_JIT_IR_LEVEL_MEMBERS_Machine(callback, name)                        \
    callback(name, Machine)
#define CL_JIT_IR_LEVEL_MEMBERS_MachineSSAMachine(callback, name)              \
    callback(name, MachineSSA) callback(name, Machine)
#define CL_JIT_IR_LEVEL_MEMBERS_Transition(callback, name)                    \
    callback(name, Transition)
#define CL_JIT_IR_LEVEL_MEMBERS_SemanticCore(callback, name)                  \
    callback(name, Semantic) callback(name, Core)
#define CL_JIT_IR_LEVEL_MEMBERS_CoreMachineSSAMachine(callback, name)          \
    callback(name, Core) callback(name, MachineSSA) callback(name, Machine)
#define CL_JIT_IR_LEVEL_MEMBERS_CoreTransition(callback, name)                \
    callback(name, Core) callback(name, Transition)
#define CL_JIT_IR_LEVEL_MEMBERS_CoreMachineSSAMachineTransition(cb, name)      \
    CL_JIT_IR_LEVEL_MEMBERS_CoreMachineSSAMachine(cb, name) cb(name, Transition)
#define CL_JIT_IR_LEVEL_MEMBERS_SemanticCoreMachineSSATransition(callback, name)\
    callback(name, Semantic) callback(name, Core) callback(name, MachineSSA)   \
        callback(name, Transition)
#define CL_JIT_LEVEL_KIND_MEMBER(name, level)                                 \
    CL_JIT_LEVEL_KIND_JOIN(CL_JIT_LEVEL_KIND_MEMBER_, level)(name)
#define CL_JIT_IR_LEVELS(set) set
#define CL_JIT_LEVEL_FAMILY_SUBKIND(subkind, family, ir_levels)               \
    CL_JIT_IR_LEVEL_MEMBERS(                                                   \
        ir_levels, CL_JIT_LEVEL_KIND_MEMBER, subkind)
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands, \
                                  attributes, subkinds)                        \
    subkinds(CL_JIT_LEVEL_FAMILY_SUBKIND, name, ir_levels)
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,        \
                           attributes)                                        \
    CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,     \
                              attributes, CL_JIT_SINGLETON_SUBKINDS)

#define CL_JIT_LEVEL_KIND_MEMBER_Machine(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Semantic(name)                               \
    name = static_cast<uint16_t>(InstructionKind::name),
#define CL_JIT_LEVEL_KIND_MEMBER_Core(name)
#define CL_JIT_LEVEL_KIND_MEMBER_MachineSSA(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Transition(name)
    enum class SemanticInstructionKind : uint16_t
    {
#include "jit/instruction.def"
    };
#undef CL_JIT_LEVEL_KIND_MEMBER_Transition
#undef CL_JIT_LEVEL_KIND_MEMBER_MachineSSA
#undef CL_JIT_LEVEL_KIND_MEMBER_Core
#undef CL_JIT_LEVEL_KIND_MEMBER_Semantic
#undef CL_JIT_LEVEL_KIND_MEMBER_Machine

#define CL_JIT_LEVEL_KIND_MEMBER_Machine(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Semantic(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Core(name)                                   \
    name = static_cast<uint16_t>(InstructionKind::name),
#define CL_JIT_LEVEL_KIND_MEMBER_MachineSSA(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Transition(name)
    enum class CoreInstructionKind : uint16_t
    {
#include "jit/instruction.def"
    };
#undef CL_JIT_LEVEL_KIND_MEMBER_Transition
#undef CL_JIT_LEVEL_KIND_MEMBER_MachineSSA
#undef CL_JIT_LEVEL_KIND_MEMBER_Core
#undef CL_JIT_LEVEL_KIND_MEMBER_Semantic
#undef CL_JIT_LEVEL_KIND_MEMBER_Machine

#define CL_JIT_LEVEL_KIND_MEMBER_Machine(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Semantic(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Core(name)
#define CL_JIT_LEVEL_KIND_MEMBER_MachineSSA(name)                              \
    name = static_cast<uint16_t>(InstructionKind::name),
#define CL_JIT_LEVEL_KIND_MEMBER_Transition(name)
    enum class MachineSSAInstructionKind : uint16_t
    {
#include "jit/instruction.def"
    };
#undef CL_JIT_LEVEL_KIND_MEMBER_Transition
#undef CL_JIT_LEVEL_KIND_MEMBER_MachineSSA
#undef CL_JIT_LEVEL_KIND_MEMBER_Core
#undef CL_JIT_LEVEL_KIND_MEMBER_Semantic
#undef CL_JIT_LEVEL_KIND_MEMBER_Machine

#define CL_JIT_LEVEL_KIND_MEMBER_Semantic(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Core(name)
#define CL_JIT_LEVEL_KIND_MEMBER_MachineSSA(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Machine(name)                                 \
    name = static_cast<uint16_t>(InstructionKind::name),
#define CL_JIT_LEVEL_KIND_MEMBER_Transition(name)
    enum class MachineInstructionKind : uint16_t
    {
#include "jit/instruction.def"
    };
#undef CL_JIT_LEVEL_KIND_MEMBER_Transition
#undef CL_JIT_LEVEL_KIND_MEMBER_Machine
#undef CL_JIT_LEVEL_KIND_MEMBER_MachineSSA
#undef CL_JIT_LEVEL_KIND_MEMBER_Core
#undef CL_JIT_LEVEL_KIND_MEMBER_Semantic

#define CL_JIT_LEVEL_KIND_MEMBER_Machine(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Semantic(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Core(name)
#define CL_JIT_LEVEL_KIND_MEMBER_MachineSSA(name)
#define CL_JIT_LEVEL_KIND_MEMBER_Transition(name)                             \
    name = static_cast<uint16_t>(InstructionKind::name),
    enum class TransitionInstructionKind : uint16_t
    {
#include "jit/instruction.def"
        // These kinds use TransitionInstruction's handwritten payload rather
        // than the graph instruction schema.
        BeginTransition =
            (13u << InstructionSubkindShift) | ReservedInstructionFamily,
        Transfer =
            (14u << InstructionSubkindShift) | ReservedInstructionFamily,
        ResumeInterpreter =
            (15u << InstructionSubkindShift) | ReservedInstructionFamily,
    };
#undef CL_JIT_LEVEL_KIND_MEMBER_Transition
#undef CL_JIT_LEVEL_KIND_MEMBER_MachineSSA
#undef CL_JIT_LEVEL_KIND_MEMBER_Core
#undef CL_JIT_LEVEL_KIND_MEMBER_Semantic
#undef CL_JIT_LEVEL_KIND_MEMBER_Machine

#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_LEVEL_FAMILY_SUBKIND
#undef CL_JIT_IR_LEVELS
#undef CL_JIT_LEVEL_KIND_MEMBER
#undef CL_JIT_IR_LEVEL_MEMBERS_SemanticCoreMachineSSATransition
#undef CL_JIT_IR_LEVEL_MEMBERS_CoreMachineSSAMachineTransition
#undef CL_JIT_IR_LEVEL_MEMBERS_CoreTransition
#undef CL_JIT_IR_LEVEL_MEMBERS_CoreMachineSSAMachine
#undef CL_JIT_IR_LEVEL_MEMBERS_MachineSSAMachine
#undef CL_JIT_IR_LEVEL_MEMBERS_Machine
#undef CL_JIT_IR_LEVEL_MEMBERS_SemanticCore
#undef CL_JIT_IR_LEVEL_MEMBERS_Transition
#undef CL_JIT_IR_LEVEL_MEMBERS_MachineSSA
#undef CL_JIT_IR_LEVEL_MEMBERS_Core
#undef CL_JIT_IR_LEVEL_MEMBERS_Semantic
#undef CL_JIT_IR_LEVEL_MEMBERS
#undef CL_JIT_LEVEL_KIND_JOIN
#undef CL_JIT_LEVEL_KIND_JOIN_INNER
    // clang-format on

    constexpr InstructionFamilyKind
    instruction_family_kind(InstructionKind kind)
    {
        return static_cast<InstructionFamilyKind>(static_cast<uint16_t>(kind) &
                                                  InstructionFamilyMask);
    }

    constexpr uint8_t instruction_subkind(InstructionKind kind)
    {
        return static_cast<uint8_t>(
            (static_cast<uint16_t>(kind) & InstructionSubkindMask) >>
            InstructionSubkindShift);
    }

    constexpr bool is_block_parameter_kind(InstructionKind kind)
    {
        return kind == InstructionKind::Parameter ||
               kind == InstructionKind::ParameterF64 ||
               kind == InstructionKind::ParameterPointer;
    }

    constexpr ResultClass instruction_result_class(InstructionKind kind)
    {
        return static_cast<ResultClass>(
            (static_cast<uint16_t>(kind) & InstructionResultClassMask) >>
            InstructionResultClassShift);
    }

    constexpr ResultClass
    instruction_result_class(TransitionInstructionKind kind)
    {
        return static_cast<ResultClass>(
            (static_cast<uint16_t>(kind) & InstructionResultClassMask) >>
            InstructionResultClassShift);
    }

    constexpr ValueRepresentation
    instruction_value_representation(InstructionKind kind)
    {
        return static_cast<ValueRepresentation>(
            (static_cast<uint16_t>(kind) & InstructionRepresentationMask) >>
            InstructionRepresentationShift);
    }

    constexpr bool
    instruction_kind_has_valid_result_encoding(InstructionKind kind)
    {
        ResultClass result_class = instruction_result_class(kind);
        ValueRepresentation representation =
            instruction_value_representation(kind);
        if(result_class == ResultClass::ProgramValue)
        {
            return representation == ValueRepresentation::TaggedValue ||
                   representation == ValueRepresentation::F64 ||
                   representation == ValueRepresentation::Pointer;
        }
        return (result_class == ResultClass::None ||
                result_class == ResultClass::Snapshot) &&
               representation == ValueRepresentation::None;
    }

    constexpr bool is_valid_instruction_kind(InstructionKind kind)
    {
        switch(kind)
        {
#define CL_JIT_VALID_INSTRUCTION_SUBKIND(subkind, family, ...)                 \
    case InstructionKind::subkind:                                             \
        return true;
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    subkinds(CL_JIT_VALID_INSTRUCTION_SUBKIND, name)
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,      \
                              attributes, CL_JIT_SINGLETON_SUBKINDS)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_VALID_INSTRUCTION_SUBKIND
        }
        return false;
    }

    struct InstructionFamilyMetadata
    {
        static constexpr uint32_t NoSideExitArguments = UINT32_MAX;
        static constexpr uint8_t NoAttributeSlot = UINT8_MAX;

        template <typename Family>
        static consteval uint8_t side_exit_region_slot_for()
        {
            if constexpr(requires { Family::AttributeIndex::side_exit_region; })
                return Family::attribute_slot(
                    Family::AttributeIndex::side_exit_region);
            return NoAttributeSlot;
        }

        template <typename Family>
        static consteval uint8_t reference_map_id_slot_for()
        {
            if constexpr(requires { Family::AttributeIndex::reference_map_id; })
                return Family::attribute_slot(
                    Family::AttributeIndex::reference_map_id);
            return NoAttributeSlot;
        }

        IRLevelMask allowed_ir_levels;
        EffectProfile must_effects;
        EffectProfile may_effects;
        ResultDefinitionKind result_definition_kind;
        uint32_t side_exit_argument_start;
        uint8_t side_exit_region_slot;
        uint8_t reference_map_id_slot;
        uint8_t fixed_operand_count;
        uint8_t attribute_count;
        uint8_t inline_slot_count;
        bool has_variadic_operands;
        bool operands_are_indirect;
        bool attributes_are_indirect;
    };

    const InstructionFamilyMetadata &
    instruction_family_metadata(InstructionFamilyKind family);

    const InstructionFamilyMetadata &
    instruction_kind_metadata(InstructionKind kind);

    constexpr bool ir_levels_include(IRLevelMask levels, IRLevelMask level)
    {
        uint8_t level_bits = static_cast<uint8_t>(level);
        return (static_cast<uint8_t>(levels) & level_bits) == level_bits;
    }

    inline bool instruction_kind_is_allowed_at(InstructionKind kind,
                                               IRLevelMask level)
    {
        IRLevelMask allowed = instruction_kind_metadata(kind).allowed_ir_levels;
        return ir_levels_include(allowed, level);
    }

    inline bool instruction_kind_is_allowed_at(InstructionKind kind,
                                               IRLevel level)
    {
        return instruction_kind_is_allowed_at(kind, ir_level_mask(level));
    }

    namespace instruction_detail
    {
        template <typename LevelKind, IRLevelMask Level,
                  typename ConcreteInstruction>
        consteval LevelKind instruction_kind_for_level()
        {
            static_assert(
                ir_levels_include(ConcreteInstruction::AllowedIRLevels, Level));
            return static_cast<LevelKind>(ConcreteInstruction::Kind);
        }
    }  // namespace instruction_detail

    template <typename ConcreteInstruction>
    consteval InstructionKind instruction_kind()
    {
        return ConcreteInstruction::Kind;
    }

    constexpr InstructionKind instruction_kind(InstructionKind kind)
    {
        return kind;
    }

    inline SemanticInstructionKind
    semantic_instruction_kind(InstructionKind kind)
    {
        assert(instruction_kind_is_allowed_at(kind, IRLevelMask::Semantic));
        return static_cast<SemanticInstructionKind>(kind);
    }

    template <typename ConcreteInstruction>
    consteval SemanticInstructionKind semantic_instruction_kind()
    {
        return instruction_detail::instruction_kind_for_level<
            SemanticInstructionKind, IRLevelMask::Semantic,
            ConcreteInstruction>();
    }

    constexpr InstructionKind instruction_kind(SemanticInstructionKind kind)
    {
        return static_cast<InstructionKind>(kind);
    }

    inline CoreInstructionKind core_instruction_kind(InstructionKind kind)
    {
        assert(instruction_kind_is_allowed_at(kind, IRLevelMask::Core));
        return static_cast<CoreInstructionKind>(kind);
    }

    template <typename ConcreteInstruction>
    consteval CoreInstructionKind core_instruction_kind()
    {
        return instruction_detail::instruction_kind_for_level<
            CoreInstructionKind, IRLevelMask::Core, ConcreteInstruction>();
    }

    constexpr InstructionKind instruction_kind(CoreInstructionKind kind)
    {
        return static_cast<InstructionKind>(kind);
    }

    inline MachineSSAInstructionKind
    machine_ssa_instruction_kind(InstructionKind kind)
    {
        assert(instruction_kind_is_allowed_at(kind, IRLevelMask::MachineSSA));
        return static_cast<MachineSSAInstructionKind>(kind);
    }

    template <typename ConcreteInstruction>
    consteval MachineSSAInstructionKind machine_ssa_instruction_kind()
    {
        return instruction_detail::instruction_kind_for_level<
            MachineSSAInstructionKind, IRLevelMask::MachineSSA,
            ConcreteInstruction>();
    }

    constexpr InstructionKind instruction_kind(MachineSSAInstructionKind kind)
    {
        return static_cast<InstructionKind>(kind);
    }

    inline MachineInstructionKind machine_instruction_kind(InstructionKind kind)
    {
        assert(instruction_kind_is_allowed_at(kind, IRLevelMask::Machine));
        return static_cast<MachineInstructionKind>(kind);
    }

    template <typename ConcreteInstruction>
    consteval MachineInstructionKind machine_instruction_kind()
    {
        return instruction_detail::instruction_kind_for_level<
            MachineInstructionKind, IRLevelMask::Machine,
            ConcreteInstruction>();
    }

    constexpr InstructionKind instruction_kind(MachineInstructionKind kind)
    {
        return static_cast<InstructionKind>(kind);
    }

    inline TransitionInstructionKind
    transition_instruction_kind(InstructionKind kind)
    {
        assert(instruction_kind_is_allowed_at(kind, IRLevelMask::Transition));
        return static_cast<TransitionInstructionKind>(kind);
    }

    template <typename ConcreteInstruction>
    consteval TransitionInstructionKind transition_instruction_kind()
    {
        return instruction_detail::instruction_kind_for_level<
            TransitionInstructionKind, IRLevelMask::Transition,
            ConcreteInstruction>();
    }

    class alignas(16) InstructionEntry
    {
    public:
        using Slot = uint32_t;

        static constexpr size_t InlineSlotCount = 3;
        static constexpr uint16_t IndirectOperandsBit = uint16_t{1} << 15;
        static constexpr uint16_t OperandCountMask = IndirectOperandsBit - 1;
        static constexpr uint16_t PoisonedStorageTag = UINT16_MAX;

        bool is_poisoned() const { return kind_ == PoisonedStorageTag; }

        InstructionKind kind() const
        {
            if(is_poisoned())
            {
                fatal_poisoned_access();
            }
            InstructionKind result = static_cast<InstructionKind>(kind_);
            assert(is_valid_instruction_kind(result));
            return result;
        }

        uint16_t operand_count() const
        {
            return operand_storage_ & OperandCountMask;
        }

        bool operands_are_indirect() const
        {
            return (operand_storage_ & IndirectOperandsBit) != 0;
        }

        Slot slot(size_t index) const
        {
            assert(index < InlineSlotCount);
            return slots_[index];
        }

    private:
        friend class CompilationStorage;
        friend class Instruction;

        InstructionEntry(InstructionKind kind, uint16_t operand_count,
                         bool indirect_operands,
                         std::span<const Slot> inline_slots)
            : kind_(static_cast<uint16_t>(kind)),
              operand_storage_(operand_count |
                               (indirect_operands ? IndirectOperandsBit : 0))
        {
            assert(operand_count <= OperandCountMask);
            assert(inline_slots.size() <= InlineSlotCount);
            for(size_t index = 0; index < inline_slots.size(); ++index)
            {
                slots_[index] = inline_slots[index];
            }
            for(size_t index = inline_slots.size(); index < InlineSlotCount;
                ++index)
            {
                slots_[index] = 0;
            }
        }

        template <size_t N>
        InstructionEntry(InstructionKind kind, uint16_t operand_count,
                         bool indirect_operands,
                         const std::array<Slot, N> &inline_slots)
            : InstructionEntry(kind, operand_count, indirect_operands,
                               std::span<const Slot>(inline_slots))
        {
        }
        [[noreturn]] static void fatal_poisoned_access();

        void poison()
        {
            assert(!is_poisoned());
            kind_ = PoisonedStorageTag;
            operand_storage_ = PoisonedStorageTag;
            for(Slot &slot: slots_)
            {
                slot = UINT32_MAX;
            }
        }

        Slot slots_[InlineSlotCount];
        uint16_t kind_;
        uint16_t operand_storage_;
    };

    static_assert(sizeof(InstructionEntry) == 16);
    static_assert(alignof(InstructionEntry) == 16);
    static_assert(std::is_standard_layout_v<InstructionEntry>);
    static_assert(std::is_trivially_destructible_v<InstructionEntry>);
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,      \
                              attributes, CL_JIT_SINGLETON_SUBKINDS)
#define CL_JIT_STATIC_ASSERT_SUBKIND(subkind, family, result)                  \
    static_assert(                                                             \
        instruction_kind_has_valid_result_encoding(InstructionKind::subkind)); \
    static_assert(instruction_family_kind(InstructionKind::subkind) ==         \
                  InstructionFamilyKind::family);                              \
    static_assert(                                                             \
        instruction_subkind(InstructionKind::subkind) ==                       \
        static_cast<uint8_t>(detail::family##SubkindIndex::subkind));          \
    static_assert(static_cast<uint16_t>(family##Subkind::subkind) ==           \
                  static_cast<uint16_t>(InstructionKind::subkind));
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    subkinds(CL_JIT_STATIC_ASSERT_SUBKIND, name, result)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_STATIC_ASSERT_SUBKIND
#undef CL_JIT_INSTRUCTION
    static_assert(!is_valid_instruction_kind(
        static_cast<InstructionKind>(InstructionEntry::PoisonedStorageTag)));

    class Instruction
    {
    public:
        using Slot = InstructionEntry::Slot;

        static constexpr size_t InlineSlotCount =
            InstructionEntry::InlineSlotCount;
        // When both ranges are indirect they share one allocation, attributes
        // first.
        static constexpr size_t IndirectAttributeSlot = 0;
        static constexpr size_t IndirectOperandSlot = InlineSlotCount - 1;
        static constexpr uint16_t IndirectOperandsBit =
            InstructionEntry::IndirectOperandsBit;
        static constexpr uint16_t OperandCountMask =
            InstructionEntry::OperandCountMask;
        static constexpr uint16_t PoisonedStorageTag =
            InstructionEntry::PoisonedStorageTag;

        InstructionId id() const { return id_; }
        const CompilationStorage *storage() const { return storage_; }
        bool is_poisoned() const;
        InstructionKind kind() const;

        template <typename TypedInstruction> TypedInstruction as() const
        {
            assert(TypedInstruction::accepts_kind(kind()));
            return TypedInstruction(storage_, id_);
        }

        ResultClass result_class() const
        {
            return instruction_result_class(kind());
        }

        ValueRepresentation value_representation() const
        {
            assert(result_class() == ResultClass::ProgramValue);
            return instruction_value_representation(kind());
        }

        bool is_block_terminator() const
        {
            return has_all_effects(
                instruction_kind_metadata(kind()).must_effects,
                EffectProfile::TerminateBlock);
        }

        EffectProfile effects() const
        {
            return instruction_kind_metadata(kind()).may_effects;
        }

        bool may_enter_safepoint() const
        {
            return has_any_effects(effects(), EffectProfile::MayEnterSafepoint);
        }

        bool has_reference_map() const
        {
            return instruction_kind_metadata(kind()).reference_map_id_slot !=
                   InstructionFamilyMetadata::NoAttributeSlot;
        }

        ReferenceMapId reference_map_id() const;

        bool has_side_exit() const
        {
            return instruction_kind_metadata(kind()).side_exit_region_slot !=
                   InstructionFamilyMetadata::NoAttributeSlot;
        }

        SideExitRegionId side_exit_region() const;
        ProgramValueRefRange side_exit_arguments() const;

        uint32_t side_exit_argument_start() const
        {
            return instruction_kind_metadata(kind()).side_exit_argument_start;
        }

        uint16_t operand_count() const;
        bool operands_are_indirect() const;
        Slot slot(size_t index) const;
        Slot operand_word(size_t index) const;

        friend bool operator==(Instruction, Instruction) = default;

    protected:
        friend class CompilationStorage;

        Instruction(const CompilationStorage *storage, InstructionId id)
            : storage_(storage), id_(id)
        {
            assert(storage != nullptr);
        }

        static InstructionEntry
        make_instruction_entry(InstructionKind kind, uint16_t operand_count,
                               bool indirect_operands,
                               std::span<const Slot> inline_slots)
        {
            return InstructionEntry(kind, operand_count, indirect_operands,
                                    inline_slots);
        }

        template <size_t N>
        static InstructionEntry
        make_instruction_entry(InstructionKind kind, uint16_t operand_count,
                               bool indirect_operands,
                               const std::array<Slot, N> &inline_slots)
        {
            return InstructionEntry(kind, operand_count, indirect_operands,
                                    inline_slots);
        }

        template <bool Indirect> Slot operand_word_at(size_t index) const
        {
            assert(index < operand_count());
            if constexpr(Indirect)
            {
                return operand_word(index);
            }
            return slot(index);
        }

        static consteval bool inline_storage_is_aligned(size_t index,
                                                        size_t storage_size)
        {
            return (offsetof(InstructionEntry, slots_) + index * sizeof(Slot)) %
                       storage_size ==
                   0;
        }

        template <bool Indirect, size_t Index, typename Storage>
        const Slot *attribute_words_at() const
        {
            constexpr size_t width = sizeof(Storage) / sizeof(Slot);
            if constexpr(Indirect)
                return indirect_attribute_words(Index, width);
            else
            {
                static_assert(Index + width <= InlineSlotCount);
                static_assert(
                    inline_storage_is_aligned(Index, sizeof(Storage)));
                return entry().slots_ + Index;
            }
        }

    private:
        const Slot *indirect_attribute_words(size_t index, size_t width) const;
        Slot attribute_word(uint8_t index,
                            const InstructionFamilyMetadata &metadata) const;
        const InstructionEntry &entry() const;

        const CompilationStorage *storage_;
        InstructionId id_;
    };

    static_assert(sizeof(Instruction) == 16);

    class ProgramValueRef
    {
    public:
        explicit ProgramValueRef(Instruction instruction)
            : instruction_(checked_instruction_id(instruction))
        {
        }

        InstructionId instruction_id() const { return instruction_; }

        friend bool operator==(ProgramValueRef, ProgramValueRef) = default;

    private:
        template <OperandClass, ValueRepresentation>
        friend auto decode_instruction_operand(uint32_t);
        template <ValueRepresentation> friend class RepresentedValueRef;
        friend class LiveRangeOrigin;
        friend class ProgramValueRefRange;

        static InstructionId checked_instruction_id(Instruction instruction)
        {
            assert(instruction.result_class() == ResultClass::ProgramValue);
            return instruction.id();
        }

        explicit ProgramValueRef(InstructionId instruction)
            : instruction_(instruction)
        {
        }

        InstructionId instruction_;
    };

    class SnapshotRef
    {
    public:
        explicit SnapshotRef(Instruction instruction)
            : instruction_(checked_instruction_id(instruction))
        {
        }

        InstructionId instruction_id() const { return instruction_; }

        friend bool operator==(SnapshotRef, SnapshotRef) = default;

    private:
        template <OperandClass, ValueRepresentation>
        friend auto decode_instruction_operand(uint32_t);

        static InstructionId checked_instruction_id(Instruction instruction)
        {
            assert(instruction.result_class() == ResultClass::Snapshot);
            return instruction.id();
        }

        explicit SnapshotRef(InstructionId instruction)
            : instruction_(instruction)
        {
        }

        InstructionId instruction_;
    };

    template <ValueRepresentation Representation> class RepresentedValueRef
    {
    public:
        explicit RepresentedValueRef(Instruction instruction)
            : reference_(instruction)
        {
            assert(instruction.value_representation() == Representation);
        }

        InstructionId instruction_id() const
        {
            return reference_.instruction_id();
        }
        operator ProgramValueRef() const { return reference_; }

        friend bool operator==(RepresentedValueRef,
                               RepresentedValueRef) = default;

    private:
        template <OperandClass, ValueRepresentation>
        friend auto decode_instruction_operand(uint32_t);

        explicit RepresentedValueRef(InstructionId instruction)
            : reference_(instruction)
        {
        }

        ProgramValueRef reference_;
    };

    using TaggedValueRef =
        RepresentedValueRef<ValueRepresentation::TaggedValue>;
    using F64Ref = RepresentedValueRef<ValueRepresentation::F64>;
    using PointerRef = RepresentedValueRef<ValueRepresentation::Pointer>;

    static_assert(sizeof(ProgramValueRef) == sizeof(uint32_t));
    static_assert(sizeof(SnapshotRef) == sizeof(uint32_t));
    static_assert(sizeof(TaggedValueRef) == sizeof(uint32_t));
    static_assert(sizeof(F64Ref) == sizeof(uint32_t));
    static_assert(sizeof(PointerRef) == sizeof(uint32_t));

    template <OperandClass Class, ValueRepresentation Representation>
    auto decode_instruction_operand(uint32_t word)
    {
        InstructionId instruction(static_cast<uint32_t>(word));
        if constexpr(Class == OperandClass::Snapshot)
        {
            static_assert(Representation == ValueRepresentation::None);
            return SnapshotRef(instruction);
        }
        else if constexpr(Representation == ValueRepresentation::TaggedValue)
        {
            return TaggedValueRef(instruction);
        }
        else if constexpr(Representation == ValueRepresentation::F64)
        {
            return F64Ref(instruction);
        }
        else
        {
            static_assert(Representation == ValueRepresentation::Pointer);
            return PointerRef(instruction);
        }
    }

    template <ValueRepresentation Representation> class RepresentedValueRefRange
    {
    public:
        RepresentedValueRefRange(Instruction instruction, uint32_t offset,
                                 uint32_t size)
            : instruction_(instruction), offset_(offset), size_(size)
        {
            assert(offset <= instruction.operand_count());
            assert(size <= instruction.operand_count() - offset);
        }

        size_t size() const { return size_; }
        bool empty() const { return size_ == 0; }

        auto operator[](size_t index) const
        {
            assert(index < size_);
            return decode_instruction_operand<OperandClass::ProgramValue,
                                              Representation>(
                instruction_.operand_word(offset_ + index));
        }

    private:
        Instruction instruction_;
        uint32_t offset_;
        uint32_t size_;
    };

    class ProgramValueRefRange
    {
    public:
        ProgramValueRefRange(Instruction instruction, uint32_t offset,
                             uint32_t size)
            : instruction_(instruction), offset_(offset), size_(size)
        {
            assert(offset <= instruction.operand_count());
            assert(size <= instruction.operand_count() - offset);
        }

        size_t size() const { return size_; }
        bool empty() const { return size_ == 0; }

        ProgramValueRef operator[](size_t index) const
        {
            assert(index < size_);
            return ProgramValueRef(
                InstructionId(instruction_.operand_word(offset_ + index)));
        }

    private:
        Instruction instruction_;
        uint32_t offset_;
        uint32_t size_;
    };

    using BytecodePC = uint64_t;
    using BytecodePCOffset = uint32_t;

    using InstructionAttributeStorage_JitCodeObject = uint32_t;
    using InstructionAttributeStorage_Shape = uint32_t;
    using InstructionAttributeStorage_ValidityCell = uint32_t;
    using InstructionAttributeStorage_TaggedValueClass = uint32_t;
    using InstructionAttributeStorage_ValueConstant = uint32_t;
    using InstructionAttributeStorage_ByteOffset = int64_t;
    using InstructionAttributeStorage_SlotIndex = uint32_t;
    using InstructionAttributeStorage_F64Bits = uint64_t;
    using InstructionAttributeStorage_PhysicalRegister = uint32_t;
    using InstructionAttributeStorage_StackOffset = uint32_t;
    using InstructionAttributeStorage_BytecodePCOffset = uint32_t;
    using InstructionAttributeStorage_SideExitRegionId = uint32_t;
    using InstructionAttributeStorage_ReferenceMapId = uint32_t;
    using InstructionAttributeStorage_BlockEdge = uint32_t;
    using InstructionAttributeStorage_NativeCallTarget = uint32_t;

    template <typename Storage>
    Storage decode_instruction_attribute_storage(const uint32_t *words)
    {
        static_assert(std::is_trivially_copyable_v<Storage>);
        static_assert(sizeof(Storage) % sizeof(uint32_t) == 0);
        Storage result;
        std::memcpy(&result, words, sizeof(result));
        return result;
    }

    template <typename Storage>
    void encode_instruction_attribute_storage(uint32_t *words, Storage value)
    {
        static_assert(std::is_trivially_copyable_v<Storage>);
        static_assert(sizeof(Storage) % sizeof(uint32_t) == 0);
        std::memcpy(words, &value, sizeof(value));
    }

    JitCodeObject *decode_instruction_attribute_JitCodeObject(
        const CompilationStorage *storage, const uint32_t *words);
    Shape *decode_instruction_attribute_Shape(const CompilationStorage *storage,
                                              const uint32_t *words);
    ValidityCell *
    decode_instruction_attribute_ValidityCell(const CompilationStorage *storage,
                                              const uint32_t *words);

    inline TaggedValueClass
    decode_instruction_attribute_TaggedValueClass(const CompilationStorage *,
                                                  const uint32_t *words)
    {
        return TaggedValueClass::from_encoded(
            decode_instruction_attribute_storage<uint32_t>(words));
    }

    inline Value decode_instruction_attribute_ValueConstant(
        const CompilationStorage *storage, const uint32_t *words)
    {
        return load_instruction_value_attribute(
            *storage, decode_instruction_attribute_storage<uint32_t>(words));
    }

    inline int64_t
    decode_instruction_attribute_ByteOffset(const CompilationStorage *,
                                            const uint32_t *words)
    {
        return decode_instruction_attribute_storage<int64_t>(words);
    }

    inline uint32_t
    decode_instruction_attribute_SlotIndex(const CompilationStorage *,
                                           const uint32_t *words)
    {
        return decode_instruction_attribute_storage<uint32_t>(words);
    }

    inline uint64_t
    decode_instruction_attribute_F64Bits(const CompilationStorage *,
                                         const uint32_t *words)
    {
        return decode_instruction_attribute_storage<uint64_t>(words);
    }

    // Check the full words before narrowing to the typed attributes.
    constexpr bool valid_physical_register_attribute(uint32_t word)
    {
        return (word >> 8) < static_cast<uint32_t>(RegisterClass::Count) &&
               (word & 0xffu) < PhysicalRegister::MaxRegistersPerClass;
    }

    inline PhysicalRegister
    decode_instruction_attribute_PhysicalRegister(const CompilationStorage *,
                                                  const uint32_t *words)
    {
        return PhysicalRegister(static_cast<RegisterClass>(words[0] >> 8),
                                static_cast<uint8_t>(words[0]));
    }

    inline StackOffset
    decode_instruction_attribute_StackOffset(const CompilationStorage *,
                                             const uint32_t *words)
    {
        return StackOffset(std::bit_cast<int32_t>(words[0]));
    }

    inline BytecodePCOffset
    decode_instruction_attribute_BytecodePCOffset(const CompilationStorage *,
                                                  const uint32_t *words)
    {
        return decode_instruction_attribute_storage<BytecodePCOffset>(words);
    }

    inline ReferenceMapId
    decode_instruction_attribute_ReferenceMapId(const CompilationStorage *,
                                                const uint32_t *words)
    {
        return ReferenceMapId(*words);
    }

    inline SideExitRegionId
    decode_instruction_attribute_SideExitRegionId(const CompilationStorage *,
                                                  const uint32_t *words)
    {
        return SideExitRegionId(*words);
    }

    BlockEdge *
    decode_instruction_attribute_BlockEdge(const CompilationStorage *storage,
                                           const uint32_t *words);

    inline NativeCallTarget decode_instruction_attribute_NativeCallTarget(
        const CompilationStorage *storage, const uint32_t *words)
    {
        return load_instruction_native_call_target_attribute(
            *storage, decode_instruction_attribute_storage<uint32_t>(words));
    }

    inline uint32_t encode_instruction_operand(TaggedValueRef reference)
    {
        return reference.instruction_id().value();
    }

    inline uint32_t encode_instruction_operand(ProgramValueRef reference)
    {
        return reference.instruction_id().value();
    }

    inline uint32_t encode_instruction_operand(F64Ref reference)
    {
        return reference.instruction_id().value();
    }

    inline uint32_t encode_instruction_operand(SnapshotRef reference)
    {
        return reference.instruction_id().value();
    }

    void encode_instruction_attribute_JitCodeObject(CompilationStorage *storage,
                                                    uint32_t *words,
                                                    JitCodeObject *target);
    void encode_instruction_attribute_Shape(CompilationStorage *storage,
                                            uint32_t *words, Shape *shape);
    void encode_instruction_attribute_ValidityCell(CompilationStorage *storage,
                                                   uint32_t *words,
                                                   ValidityCell *validity);

    inline void encode_instruction_attribute_TaggedValueClass(
        CompilationStorage *, uint32_t *words, TaggedValueClass value_class)
    {
        encode_instruction_attribute_storage(words, value_class.encoded());
    }

    inline void
    encode_instruction_attribute_ValueConstant(CompilationStorage *storage,
                                               uint32_t *words, Value value)
    {
        encode_instruction_attribute_storage(
            words, store_instruction_value_attribute(*storage, value));
    }

    inline void encode_instruction_attribute_ByteOffset(CompilationStorage *,
                                                        uint32_t *words,
                                                        int64_t value)
    {
        encode_instruction_attribute_storage(words, value);
    }

    inline void encode_instruction_attribute_SlotIndex(CompilationStorage *,
                                                       uint32_t *words,
                                                       uint32_t value)
    {
        encode_instruction_attribute_storage(words, value);
    }

    inline void encode_instruction_attribute_F64Bits(CompilationStorage *,
                                                     uint32_t *words,
                                                     uint64_t bits)
    {
        encode_instruction_attribute_storage(words, bits);
    }

    inline void encode_instruction_attribute_PhysicalRegister(
        CompilationStorage *, uint32_t *words, PhysicalRegister reg)
    {
        words[0] =
            (static_cast<uint32_t>(reg.register_class()) << 8) | reg.number();
    }

    inline void encode_instruction_attribute_StackOffset(CompilationStorage *,
                                                         uint32_t *words,
                                                         StackOffset location)
    {
        words[0] = std::bit_cast<uint32_t>(location.byte_offset());
    }

    inline void encode_instruction_attribute_BytecodePCOffset(
        CompilationStorage *, uint32_t *words, BytecodePCOffset pc_offset)
    {
        encode_instruction_attribute_storage(words, pc_offset);
    }

    inline void encode_instruction_attribute_ReferenceMapId(
        CompilationStorage *, uint32_t *words, ReferenceMapId id)
    {
        *words = id.value();
    }

    inline void encode_instruction_attribute_SideExitRegionId(
        CompilationStorage *, uint32_t *words, SideExitRegionId region)
    {
        *words = region.value();
    }

    void encode_instruction_attribute_BlockEdge(CompilationStorage *,
                                                uint32_t *words,
                                                BlockEdge *edge);

    inline void encode_instruction_attribute_NativeCallTarget(
        CompilationStorage *storage, uint32_t *words, NativeCallTarget target)
    {
        assert(target.function != nullptr);
        encode_instruction_attribute_storage(
            words,
            store_instruction_native_call_target_attribute(*storage, target));
    }

    struct InstructionConstructorEnd
    {
    };

    // Representative simplified expansion of the schema-generated classes:
    //
    // class ShapeGuardInstruction : public Instruction
    // {
    // public:
    //     static constexpr ResultClass Result = ResultClass::ProgramValue;
    //     static constexpr ValueRepresentation Representation =
    //         ValueRepresentation::TaggedValue;
    //     static constexpr EffectProfile MustEffects = EffectProfile::None;
    //     static constexpr EffectProfile MayEffects =
    //         EffectProfile::SideExit;
    //     static constexpr IRLevelMask AllowedIRLevels = IRLevelMask::Core;
    //     static constexpr bool IsVariadic = false;
    //     static constexpr bool OperandsAreIndirect = false;
    //
    //     TaggedValueRef object() const;
    //     SnapshotRef snapshot() const;
    //     Shape *expected_shape() const;
    //     ShapeGuardSubkind subkind() const;
    //
    // protected:
    //     ShapeGuardInstruction(InstructionEntry *entry,
    //                           const CompilationStorage *storage);
    // };
    //
    // Each family factory receives CompilationStorage, allocates indirect
    // operand storage when required, and translates typed attributes through
    // their storage pools. The macros below generate this construction and the
    // typed accessor definitions from instruction.def.

    // clang-format off
#define CL_JIT_JOIN_INNER(first, second) first##second
#define CL_JIT_JOIN(first, second) CL_JIT_JOIN_INNER(first, second)
#define CL_JIT_OPERAND_TYPE_ProgramValue_TaggedValue TaggedValueRef
#define CL_JIT_OPERAND_TYPE_ProgramValue_F64 F64Ref
#define CL_JIT_OPERAND_TYPE_ProgramValue_Pointer PointerRef
#define CL_JIT_OPERAND_TYPE_Snapshot_None SnapshotRef
#define CL_JIT_OPERAND_TYPE_INNER(operand_class, representation)               \
    CL_JIT_OPERAND_TYPE_##operand_class##_##representation
#define CL_JIT_OPERAND_TYPE(operand_class, representation)                     \
    CL_JIT_OPERAND_TYPE_INNER(operand_class, representation)
#define CL_JIT_ATTRIBUTE_TYPE_JitCodeObject JitCodeObject *
#define CL_JIT_ATTRIBUTE_TYPE_Shape Shape *
#define CL_JIT_ATTRIBUTE_TYPE_ValidityCell ValidityCell *
#define CL_JIT_ATTRIBUTE_TYPE_TaggedValueClass TaggedValueClass
#define CL_JIT_ATTRIBUTE_TYPE_ValueConstant Value
#define CL_JIT_ATTRIBUTE_TYPE_ByteOffset int64_t
#define CL_JIT_ATTRIBUTE_TYPE_SlotIndex uint32_t
#define CL_JIT_ATTRIBUTE_TYPE_F64Bits uint64_t
#define CL_JIT_ATTRIBUTE_TYPE_PhysicalRegister PhysicalRegister
#define CL_JIT_ATTRIBUTE_TYPE_StackOffset StackOffset
#define CL_JIT_ATTRIBUTE_TYPE_BytecodePCOffset BytecodePCOffset
#define CL_JIT_ATTRIBUTE_TYPE_SideExitRegionId SideExitRegionId
#define CL_JIT_ATTRIBUTE_TYPE_ReferenceMapId ReferenceMapId
#define CL_JIT_ATTRIBUTE_TYPE_BlockEdge BlockEdge *
#define CL_JIT_ATTRIBUTE_TYPE_NativeCallTarget NativeCallTarget
#define CL_JIT_ATTRIBUTE_TYPE(attribute_class)                                 \
    CL_JIT_JOIN(CL_JIT_ATTRIBUTE_TYPE_, attribute_class)
#define CL_JIT_DECLARE_OPERAND_INDEX(name, operand_class, representation) name,
#define CL_JIT_DECLARE_VARIADIC_INDEX(name, operand_class, representation) name,
#define CL_JIT_DECLARE_PROGRAM_VALUES_INDEX(name, role) name,
#define CL_JIT_IR_LEVELS(set) IRLevelMask::set
#define CL_JIT_RESULT(result_class, representation, definition_kind)           \
    (InstructionResultInfo{ResultClass::result_class,                          \
                           ValueRepresentation::representation,                \
                           ResultDefinitionKind::definition_kind})
#define CL_JIT_EFFECT_BOUNDS(must_effects, may_effects)                         \
    (InstructionEffectBounds{EffectProfile::must_effects,                      \
                             EffectProfile::may_effects})
#define CL_JIT_EFFECT_BOUNDS_MAY_TWO(must_effects, may_first, may_second)       \
    (InstructionEffectBounds{EffectProfile::must_effects,                      \
                             EffectProfile::may_first |                        \
                                 EffectProfile::may_second})
#define CL_JIT_EFFECT_BOUNDS_MAY_THREE(must_effects, first, second, third) \
    (InstructionEffectBounds{EffectProfile::must_effects, \
                             EffectProfile::first | EffectProfile::second | \
                                 EffectProfile::third})
#define CL_JIT_EXACT_EFFECTS_TWO(first, second)                                 \
    (InstructionEffectBounds{EffectProfile::first | EffectProfile::second,     \
                             EffectProfile::first | EffectProfile::second})
#define CL_JIT_EXACT_EFFECTS_THREE(first, second, third)                        \
    (InstructionEffectBounds{                                                  \
        EffectProfile::first | EffectProfile::second | EffectProfile::third,   \
        EffectProfile::first | EffectProfile::second | EffectProfile::third})
#define CL_JIT_COUNT_FIXED_OPERAND(...) +1
#define CL_JIT_COUNT_NO_OPERAND(...) +0
#define CL_JIT_HAS_NO_VARIADIC(...) || false
#define CL_JIT_HAS_VARIADIC(...) || true
#define CL_JIT_DECLARE_FIXED_PARAMETER(name, operand_class, representation)    \
    CL_JIT_OPERAND_TYPE(operand_class, representation) name,
#define CL_JIT_DECLARE_VARIADIC_PARAMETER(name, operand_class, representation) \
    std::span<const CL_JIT_OPERAND_TYPE(operand_class, representation)> name,
#define CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER(name, role)                    \
    std::span<const ProgramValueRef> name,
#define CL_JIT_DECLARE_ATTRIBUTE_PARAMETER(name, attribute_class)              \
    CL_JIT_ATTRIBUTE_TYPE(attribute_class) name,
#define CL_JIT_PASS_ARGUMENT(name, ...) name,
#define CL_JIT_IGNORE_ARGUMENT(name, ...) (void)name;
#define CL_JIT_COUNT_INDIRECT_FIXED(name, ...) (void)name;
#define CL_JIT_COUNT_INDIRECT_VARIADIC(name, ...) n_slots += name.size();
#define CL_JIT_COUNT_INDIRECT_PROGRAM_VALUES(name, role) n_slots += name.size();
#define CL_JIT_COUNT_LOGICAL_FIXED(name, ...) (void)name;
#define CL_JIT_COUNT_LOGICAL_VARIADIC(name, ...) n_operands += name.size();
#define CL_JIT_COUNT_LOGICAL_PROGRAM_VALUES(name, role) n_operands += name.size();
#define CL_JIT_SKIP_INLINE(...)
#define CL_JIT_COUNT_ATTRIBUTE_WORDS(name, attribute_class)                    \
    +sizeof(InstructionAttributeStorage_##attribute_class) / sizeof(Slot)
#define CL_JIT_CHECK_ATTRIBUTE_ALIGNMENT(name, attribute_class)                \
    aligned = aligned &&                                                       \
              inline_storage_is_aligned(                                       \
                  offset, sizeof(InstructionAttributeStorage_##attribute_class)); \
    offset +=                                                                  \
        sizeof(InstructionAttributeStorage_##attribute_class) / sizeof(Slot);
#define CL_JIT_FIND_ATTRIBUTE_SLOT(name, attribute_class)                      \
    if(current == target)                                                      \
    {                                                                          \
        return offset;                                                         \
    }                                                                          \
    ++current;                                                                 \
    offset +=                                                                  \
        sizeof(InstructionAttributeStorage_##attribute_class) / sizeof(Slot);
#define CL_JIT_WRITE_FIXED_INLINE(name, ...)                                   \
    inline_slots[index++] = encode_instruction_operand(name);
#define CL_JIT_WRITE_ATTRIBUTE(name, attribute_class)                          \
    encode_instruction_attribute_##attribute_class(                           \
        storage, attribute_slots.data() + index, name);                        \
    index +=                                                                   \
        sizeof(InstructionAttributeStorage_##attribute_class) / sizeof(Slot);
#define CL_JIT_WRITE_INDIRECT_FIXED(name, ...)                                 \
    indirect_slots[index++] = encode_instruction_operand(name);
#define CL_JIT_WRITE_INDIRECT_VARIADIC(name, ...)                              \
    for(const auto &operand: name)                                             \
    {                                                                          \
        indirect_slots[index++] = encode_instruction_operand(operand);         \
    }
#define CL_JIT_WRITE_INDIRECT_PROGRAM_VALUES(name, role)                       \
    for(ProgramValueRef value: name)                                           \
    {                                                                          \
        indirect_slots[index++] = encode_instruction_operand(value);           \
    }
#define CL_JIT_DECLARE_ATTRIBUTE_INDEX(name, attribute_class) name,
#define CL_JIT_PRIVATE private:
#define CL_JIT_DECLARE_FIXED_ACCESSOR(name, operand_class, representation)     \
    static constexpr uint32_t name##_operand_index =                           \
        static_cast<uint32_t>(OperandIndex::name);                             \
    auto name() const                                                          \
    {                                                                          \
        constexpr size_t index = static_cast<size_t>(OperandIndex::name);      \
        return decode_instruction_operand<                                     \
            OperandClass::operand_class, ValueRepresentation::representation>( \
            operand_word_at<OperandsAreIndirect>(index));                      \
    }
#define CL_JIT_DECLARE_VARIADIC_ACCESSOR(name, operand_class, representation)  \
    static constexpr uint32_t name##_operand_index =                           \
        static_cast<uint32_t>(OperandIndex::name);                             \
    auto name() const                                                          \
    {                                                                          \
        static_assert(OperandClass::operand_class ==                           \
                      OperandClass::ProgramValue);                             \
        constexpr size_t index = static_cast<size_t>(OperandIndex::name);      \
        return RepresentedValueRefRange<ValueRepresentation::representation>(  \
            *this, static_cast<uint32_t>(index), operand_count() - index);      \
    }
#define CL_JIT_DECLARE_PROGRAM_VALUES_ACCESSOR(name, role)                     \
    static constexpr uint32_t name##_operand_index =                           \
        static_cast<uint32_t>(OperandIndex::name);                             \
    ProgramValueRefRange name() const                                          \
    {                                                                          \
        constexpr size_t index = static_cast<size_t>(OperandIndex::name);      \
        return ProgramValueRefRange(                                           \
            *this, static_cast<uint32_t>(index), operand_count() - index);      \
    }
#define CL_JIT_DECLARE_ATTRIBUTE_ACCESSOR(name, attribute_class)               \
    auto name() const                                                          \
    {                                                                          \
        constexpr size_t index = attribute_slot(AttributeIndex::name);         \
        return decode_instruction_attribute_##attribute_class(                 \
            storage(),                                                        \
            attribute_words_at<AttributesAreIndirect, index,                   \
                               InstructionAttributeStorage_##attribute_class>());\
    }
#define CL_JIT_DECLARE_SINGLETON_IDENTITY(name)                               \
    static constexpr name##Subkind Subkind = name##Subkind::name;             \
    static constexpr InstructionKind Kind = InstructionKind::name;            \
    static constexpr bool accepts_kind(InstructionKind kind)                  \
    {                                                                          \
        return kind == Kind;                                                   \
    }
#define CL_JIT_DECLARE_FAMILY_IDENTITY(name)                                  \
    static constexpr bool accepts_kind(InstructionKind kind)                  \
    {                                                                          \
        return instruction_family_kind(kind) == FamilyKind;                    \
    }
#define CL_JIT_DECLARE_INSTRUCTION_FAMILY(                                    \
    name, ir_levels, result, effects, operands, attributes, class_modifier,   \
    identity)                                                                  \
    class name##Instruction class_modifier : public Instruction                \
    {                                                                          \
    private:                                                                   \
        friend struct InstructionFamilyMetadata;                               \
        enum class OperandIndex : size_t                                       \
        {                                                                      \
            operands(CL_JIT_DECLARE_OPERAND_INDEX,                             \
                     CL_JIT_DECLARE_VARIADIC_INDEX,                            \
                     CL_JIT_DECLARE_PROGRAM_VALUES_INDEX) Count,               \
        };                                                                     \
        enum class AttributeIndex : size_t                                     \
        {                                                                      \
            attributes(CL_JIT_DECLARE_ATTRIBUTE_INDEX) Count,                  \
        };                                                                     \
        static constexpr size_t FixedOperandCount =                            \
            0 operands(CL_JIT_COUNT_FIXED_OPERAND, CL_JIT_COUNT_NO_OPERAND,    \
                       CL_JIT_COUNT_NO_OPERAND);                               \
        static constexpr size_t AttributeCount =                               \
            static_cast<size_t>(AttributeIndex::Count);                        \
        static constexpr size_t AttributeWordCount =                           \
            0 attributes(CL_JIT_COUNT_ATTRIBUTE_WORDS);                        \
        static constexpr bool DirectAttributesAligned = [] {                   \
            size_t offset = FixedOperandCount;                                 \
            bool aligned = true;                                               \
            attributes(CL_JIT_CHECK_ATTRIBUTE_ALIGNMENT)                      \
            (void)offset;                                                      \
            return aligned;                                                    \
        }();                                                                   \
        static constexpr bool IndirectAttributesAligned = [] {                 \
            size_t offset = 0;                                                 \
            bool aligned = true;                                               \
            attributes(CL_JIT_CHECK_ATTRIBUTE_ALIGNMENT)                      \
            (void)offset;                                                      \
            return aligned;                                                    \
        }();                                                                   \
                                                                               \
    public:                                                                    \
        using Family = name##Instruction;                                      \
        using SubkindType = name##Subkind;                                     \
        static constexpr InstructionFamilyKind FamilyKind =                    \
            InstructionFamilyKind::name;                                      \
        identity(name)                                                         \
        static constexpr ResultClass Result = (result).result_class;           \
        static constexpr ValueRepresentation Representation =                  \
            (result).representation;                                           \
        static constexpr EffectProfile MustEffects = (effects).must_effects;   \
        static constexpr EffectProfile MayEffects = (effects).may_effects;     \
        static constexpr IRLevelMask AllowedIRLevels = ir_levels;              \
        static constexpr bool IsVariadic = false operands(                     \
            CL_JIT_HAS_NO_VARIADIC, CL_JIT_HAS_VARIADIC, CL_JIT_HAS_VARIADIC); \
        static constexpr bool OperandsAreIndirect =                            \
            IsVariadic ||                                                      \
            FixedOperandCount + AttributeWordCount > InlineSlotCount ||        \
            !DirectAttributesAligned;                                          \
        static constexpr bool AttributesAreIndirect =                          \
            OperandsAreIndirect &&                                             \
            (AttributeWordCount > IndirectOperandSlot ||                       \
             !IndirectAttributesAligned);                                      \
                                                                               \
        name##Subkind subkind() const                                          \
        {                                                                      \
            assert(accepts_kind(Instruction::kind()));                         \
            return static_cast<name##Subkind>(                                 \
                static_cast<uint16_t>(Instruction::kind()));                   \
        }                                                                      \
                                                                               \
        static size_t n_indirect_slots_for(                                    \
            operands(CL_JIT_DECLARE_FIXED_PARAMETER,                           \
                     CL_JIT_DECLARE_VARIADIC_PARAMETER,                        \
                     CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER)                  \
                attributes(CL_JIT_DECLARE_ATTRIBUTE_PARAMETER)                 \
                    InstructionConstructorEnd = {})                            \
        {                                                                      \
            size_t n_operands = FixedOperandCount;                             \
            operands(CL_JIT_COUNT_LOGICAL_FIXED,                              \
                     CL_JIT_COUNT_LOGICAL_VARIADIC,                           \
                     CL_JIT_COUNT_LOGICAL_PROGRAM_VALUES)                     \
            attributes(CL_JIT_IGNORE_ARGUMENT)                                \
            assert(n_operands <= OperandCountMask);                            \
            (void)n_operands;                                                  \
            size_t n_slots = FixedOperandCount;                                \
            operands(CL_JIT_COUNT_INDIRECT_FIXED,                              \
                     CL_JIT_COUNT_INDIRECT_VARIADIC,                           \
                     CL_JIT_COUNT_INDIRECT_PROGRAM_VALUES)                     \
            attributes(CL_JIT_IGNORE_ARGUMENT)                                \
            return n_slots + (AttributesAreIndirect ? AttributeWordCount : 0); \
        }                                                                      \
                                                                               \
    operands(CL_JIT_DECLARE_FIXED_ACCESSOR, CL_JIT_DECLARE_VARIADIC_ACCESSOR,  \
             CL_JIT_DECLARE_PROGRAM_VALUES_ACCESSOR)                           \
                                                                               \
    CL_JIT_PRIVATE                                                             \
        static constexpr size_t AttributeBase =                                \
            OperandsAreIndirect ? 0 : FixedOperandCount;                       \
        static consteval size_t attribute_slot(AttributeIndex target_index)    \
        {                                                                      \
            size_t target = static_cast<size_t>(target_index);                 \
            size_t current = 0;                                                \
            size_t offset = AttributeBase;                                     \
            attributes(CL_JIT_FIND_ATTRIBUTE_SLOT)                            \
            (void)target;                                                      \
            (void)current;                                                     \
            assert(current == target);                                         \
            return offset;                                                     \
        }                                                                      \
        static constexpr size_t InlineSlotCountForKind =                       \
            OperandsAreIndirect ? InlineSlotCount                              \
                                : AttributeBase + AttributeWordCount;          \
        static_assert(InlineSlotCountForKind <= InlineSlotCount);              \
                                                                               \
    public:                                                                    \
        attributes(CL_JIT_DECLARE_ATTRIBUTE_ACCESSOR)                          \
                                                                               \
    private:                                                                   \
        static uint16_t                                                        \
        operand_count_for(operands(CL_JIT_DECLARE_FIXED_PARAMETER,             \
                                   CL_JIT_DECLARE_VARIADIC_PARAMETER,          \
                                   CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER)    \
                              attributes(CL_JIT_DECLARE_ATTRIBUTE_PARAMETER)   \
                                  InstructionConstructorEnd = {})              \
        {                                                                      \
            size_t n_operands = FixedOperandCount;                             \
            operands(CL_JIT_COUNT_LOGICAL_FIXED,                               \
                     CL_JIT_COUNT_LOGICAL_VARIADIC,                            \
                     CL_JIT_COUNT_LOGICAL_PROGRAM_VALUES)                      \
            attributes(CL_JIT_IGNORE_ARGUMENT)                                \
            assert(n_operands <= OperandCountMask);                            \
            return static_cast<uint16_t>(n_operands);                          \
        }                                                                      \
                                                                               \
        static std::array<Slot, FixedOperandCount + AttributeWordCount>        \
        fixed_inline_slots(CompilationStorage *storage,                        \
                           operands(CL_JIT_DECLARE_FIXED_PARAMETER,            \
                                    CL_JIT_DECLARE_VARIADIC_PARAMETER,         \
                                    CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER)   \
                               attributes(CL_JIT_DECLARE_ATTRIBUTE_PARAMETER)  \
                                   InstructionConstructorEnd = {})             \
        {                                                                      \
            std::array<Slot, FixedOperandCount + AttributeWordCount>           \
                inline_slots{};                                                \
            size_t index = 0;                                                  \
            operands(CL_JIT_WRITE_FIXED_INLINE, CL_JIT_SKIP_INLINE,            \
                     CL_JIT_SKIP_INLINE)                                       \
            initialize_attributes(                                             \
                storage, std::span<Slot>(inline_slots).subspan(index),         \
                attributes(CL_JIT_PASS_ARGUMENT){});                           \
            return inline_slots;                                               \
        }                                                                      \
                                                                               \
        static void initialize_attributes(                                     \
            CompilationStorage *storage, std::span<Slot> attribute_slots,      \
            attributes(CL_JIT_DECLARE_ATTRIBUTE_PARAMETER)                     \
                InstructionConstructorEnd = {})                                \
        {                                                                      \
            size_t index = 0;                                                  \
            attributes(CL_JIT_WRITE_ATTRIBUTE)                                 \
            (void)index;                                                       \
            assert(index == attribute_slots.size());                           \
        }                                                                      \
                                                                               \
        static void initialize_indirect_slots(                                 \
            std::span<Slot> indirect_slots,                                   \
            operands(CL_JIT_DECLARE_FIXED_PARAMETER,                           \
                     CL_JIT_DECLARE_VARIADIC_PARAMETER,                        \
                     CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER)                  \
                attributes(CL_JIT_DECLARE_ATTRIBUTE_PARAMETER)                 \
                    InstructionConstructorEnd = {})                            \
        {                                                                      \
            size_t index = 0;                                                  \
            operands(CL_JIT_WRITE_INDIRECT_FIXED,                              \
                     CL_JIT_WRITE_INDIRECT_VARIADIC,                           \
                     CL_JIT_WRITE_INDIRECT_PROGRAM_VALUES)                     \
            attributes(CL_JIT_IGNORE_ARGUMENT)                                \
            (void)index;                                                       \
            assert(index == indirect_slots.size());                            \
        }                                                                      \
                                                                               \
        static std::array<Slot, InlineSlotCount> indirect_inline_slots(        \
            CompilationStorage *storage, uint32_t indirect_offset,             \
            std::span<Slot> indirect_slots,                                   \
            operands(CL_JIT_DECLARE_FIXED_PARAMETER,                           \
                     CL_JIT_DECLARE_VARIADIC_PARAMETER,                        \
                     CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER)                  \
                attributes(CL_JIT_DECLARE_ATTRIBUTE_PARAMETER)                 \
                    InstructionConstructorEnd = {})                            \
        {                                                                      \
            std::array<Slot, InlineSlotCount> inline_slots{};                  \
            std::span<Slot> attribute_slots = inline_slots;                    \
            if constexpr(AttributesAreIndirect)                                \
            {                                                                  \
                inline_slots[IndirectAttributeSlot] = indirect_offset;         \
                attribute_slots = indirect_slots.first(AttributeWordCount);    \
                indirect_slots = indirect_slots.subspan(AttributeWordCount);   \
                indirect_offset += AttributeWordCount;                         \
            }                                                                  \
            initialize_attributes(storage,                                     \
                                  attribute_slots.first(AttributeWordCount),   \
                                  attributes(CL_JIT_PASS_ARGUMENT){});         \
            inline_slots[IndirectOperandSlot] = indirect_offset;               \
            initialize_indirect_slots(                                         \
                indirect_slots,                                                \
                operands(CL_JIT_PASS_ARGUMENT, CL_JIT_PASS_ARGUMENT,           \
                         CL_JIT_PASS_ARGUMENT)                                 \
                    attributes(CL_JIT_PASS_ARGUMENT){});                       \
            return inline_slots;                                               \
        }                                                                      \
                                                                               \
    protected:                                                                 \
        name##Instruction(const CompilationStorage *storage, InstructionId id) \
            : Instruction(storage, id)                                         \
        {                                                                      \
        }                                                                      \
                                                                               \
    private:                                                                   \
        friend class CompilationStorage;                                       \
        friend class Instruction;                                              \
        static constexpr InstructionKind encoded_kind(name##Subkind subkind)  \
        {                                                                      \
            InstructionKind kind = static_cast<InstructionKind>(              \
                static_cast<uint16_t>(subkind));                               \
            assert(accepts_kind(kind));                                        \
            return kind;                                                       \
        }                                                                      \
                                                                               \
        static InstructionEntry make_entry(                                    \
            CompilationStorage &storage, name##Subkind subkind,                \
            operands(CL_JIT_DECLARE_FIXED_PARAMETER,                           \
                     CL_JIT_DECLARE_VARIADIC_PARAMETER,                        \
                     CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER)                  \
                attributes(CL_JIT_DECLARE_ATTRIBUTE_PARAMETER)                 \
                    InstructionConstructorEnd = {})                            \
        {                                                                      \
            if constexpr(OperandsAreIndirect)                                  \
            {                                                                  \
                InstructionOperandAllocation indirect =                        \
                    allocate_instruction_operands(                             \
                        storage, n_indirect_slots_for(                         \
                                     operands(CL_JIT_PASS_ARGUMENT,            \
                                              CL_JIT_PASS_ARGUMENT,            \
                                              CL_JIT_PASS_ARGUMENT)            \
                                         attributes(CL_JIT_PASS_ARGUMENT){})); \
                return make_instruction_entry(                                \
                    encoded_kind(subkind),                                     \
                    operand_count_for(                                         \
                        operands(CL_JIT_PASS_ARGUMENT,                         \
                                 CL_JIT_PASS_ARGUMENT,                         \
                                 CL_JIT_PASS_ARGUMENT)                         \
                            attributes(CL_JIT_PASS_ARGUMENT){}),               \
                    true, indirect_inline_slots(                               \
                              &storage, indirect.offset, indirect.words,       \
                              operands(CL_JIT_PASS_ARGUMENT,                   \
                                       CL_JIT_PASS_ARGUMENT,                   \
                                       CL_JIT_PASS_ARGUMENT)                   \
                                  attributes(CL_JIT_PASS_ARGUMENT){}));        \
            }                                                                  \
            else                                                               \
            {                                                                  \
                return make_instruction_entry(                                \
                    encoded_kind(subkind),                                     \
                    static_cast<uint16_t>(FixedOperandCount), false,           \
                    fixed_inline_slots(                                        \
                        &storage,                                               \
                        operands(CL_JIT_PASS_ARGUMENT,                         \
                                 CL_JIT_PASS_ARGUMENT,                         \
                                 CL_JIT_PASS_ARGUMENT)                         \
                            attributes(CL_JIT_PASS_ARGUMENT){}));              \
            }                                                                  \
        }                                                                      \
    };                                                                         \
    static_assert(sizeof(name##Instruction) == sizeof(Instruction));           \
    static_assert(std::is_base_of_v<Instruction, name##Instruction>);          \
    static_assert(std::is_trivially_destructible_v<name##Instruction>);        \
    static_assert(name##Instruction::AllowedIRLevels != IRLevelMask::None);
#define CL_JIT_DECLARE_CONCRETE_SUBKIND(subkind, family, ...)                  \
    class subkind##Instruction final : public family##Instruction              \
    {                                                                          \
    public:                                                                    \
        using Family = family##Instruction;                                    \
        static constexpr family##Subkind Subkind =                             \
            family##Subkind::subkind;                                          \
        static constexpr InstructionKind Kind = InstructionKind::subkind;     \
        static constexpr bool accepts_kind(InstructionKind kind)              \
        {                                                                      \
            return kind == Kind;                                               \
        }                                                                      \
                                                                               \
    private:                                                                   \
        friend class CompilationStorage;                                       \
        friend class Instruction;                                              \
        subkind##Instruction(const CompilationStorage *storage,                \
                             InstructionId id)                                 \
            : family##Instruction(storage, id)                                 \
        {                                                                      \
        }                                                                      \
    };                                                                         \
    static_assert(sizeof(subkind##Instruction) == sizeof(Instruction));        \
    static_assert(                                                             \
        std::is_base_of_v<family##Instruction, subkind##Instruction>);         \
    static_assert(std::is_trivially_destructible_v<subkind##Instruction>);
#define CL_JIT_ASSERT_CONCRETE_SUBKIND(subkind, family, ...)                   \
    static_assert(family##Instruction::Result ==                               \
                  instruction_result_class(InstructionKind::subkind));         \
    static_assert(family##Instruction::Representation ==                       \
                  instruction_value_representation(InstructionKind::subkind));
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands, \
                                  attributes, subkinds)                        \
    CL_JIT_DECLARE_INSTRUCTION_FAMILY(                                         \
        name, ir_levels, result, effects, operands, attributes, ,              \
        CL_JIT_DECLARE_FAMILY_IDENTITY)                                        \
    subkinds(CL_JIT_DECLARE_CONCRETE_SUBKIND, name)                            \
    subkinds(CL_JIT_ASSERT_CONCRETE_SUBKIND, name)
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_DECLARE_INSTRUCTION_FAMILY(                                         \
        name, ir_levels, result, effects, operands, attributes, final,         \
        CL_JIT_DECLARE_SINGLETON_IDENTITY)                                     \
    CL_JIT_SINGLETON_SUBKINDS(CL_JIT_ASSERT_CONCRETE_SUBKIND, name)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_ASSERT_CONCRETE_SUBKIND
#undef CL_JIT_DECLARE_CONCRETE_SUBKIND
#undef CL_JIT_DECLARE_INSTRUCTION_FAMILY
#undef CL_JIT_DECLARE_FAMILY_IDENTITY
#undef CL_JIT_DECLARE_SINGLETON_IDENTITY
#undef CL_JIT_EXACT_EFFECTS_THREE
#undef CL_JIT_EXACT_EFFECTS_TWO
#undef CL_JIT_EFFECT_BOUNDS_MAY_THREE
#undef CL_JIT_EFFECT_BOUNDS_MAY_TWO
#undef CL_JIT_EFFECT_BOUNDS
#undef CL_JIT_RESULT
#undef CL_JIT_IR_LEVELS
#undef CL_JIT_DECLARE_ATTRIBUTE_ACCESSOR
#undef CL_JIT_DECLARE_PROGRAM_VALUES_ACCESSOR
#undef CL_JIT_DECLARE_VARIADIC_ACCESSOR
#undef CL_JIT_DECLARE_FIXED_ACCESSOR
#undef CL_JIT_PRIVATE
#undef CL_JIT_DECLARE_ATTRIBUTE_INDEX
#undef CL_JIT_HAS_VARIADIC
#undef CL_JIT_HAS_NO_VARIADIC
#undef CL_JIT_COUNT_NO_OPERAND
#undef CL_JIT_COUNT_FIXED_OPERAND
#undef CL_JIT_DECLARE_PROGRAM_VALUES_INDEX
#undef CL_JIT_DECLARE_VARIADIC_INDEX
#undef CL_JIT_DECLARE_OPERAND_INDEX
#undef CL_JIT_WRITE_INDIRECT_PROGRAM_VALUES
#undef CL_JIT_WRITE_INDIRECT_VARIADIC
#undef CL_JIT_WRITE_INDIRECT_FIXED
#undef CL_JIT_WRITE_ATTRIBUTE
#undef CL_JIT_WRITE_FIXED_INLINE
#undef CL_JIT_FIND_ATTRIBUTE_SLOT
#undef CL_JIT_CHECK_ATTRIBUTE_ALIGNMENT
#undef CL_JIT_COUNT_ATTRIBUTE_WORDS
#undef CL_JIT_SKIP_INLINE
#undef CL_JIT_COUNT_LOGICAL_PROGRAM_VALUES
#undef CL_JIT_COUNT_LOGICAL_VARIADIC
#undef CL_JIT_COUNT_LOGICAL_FIXED
#undef CL_JIT_COUNT_INDIRECT_PROGRAM_VALUES
#undef CL_JIT_COUNT_INDIRECT_VARIADIC
#undef CL_JIT_COUNT_INDIRECT_FIXED
#undef CL_JIT_IGNORE_ARGUMENT
#undef CL_JIT_PASS_ARGUMENT
#undef CL_JIT_DECLARE_ATTRIBUTE_PARAMETER
#undef CL_JIT_DECLARE_PROGRAM_VALUES_PARAMETER
#undef CL_JIT_DECLARE_VARIADIC_PARAMETER
#undef CL_JIT_DECLARE_FIXED_PARAMETER
#undef CL_JIT_ATTRIBUTE_TYPE
#undef CL_JIT_ATTRIBUTE_TYPE_BlockEdge
#undef CL_JIT_ATTRIBUTE_TYPE_NativeCallTarget
#undef CL_JIT_ATTRIBUTE_TYPE_ReferenceMapId
#undef CL_JIT_ATTRIBUTE_TYPE_SideExitRegionId
#undef CL_JIT_ATTRIBUTE_TYPE_BytecodePCOffset
#undef CL_JIT_ATTRIBUTE_TYPE_StackOffset
#undef CL_JIT_ATTRIBUTE_TYPE_PhysicalRegister
#undef CL_JIT_ATTRIBUTE_TYPE_ByteOffset
#undef CL_JIT_ATTRIBUTE_TYPE_SlotIndex
#undef CL_JIT_ATTRIBUTE_TYPE_F64Bits
#undef CL_JIT_ATTRIBUTE_TYPE_ValueConstant
#undef CL_JIT_ATTRIBUTE_TYPE_TaggedValueClass
#undef CL_JIT_ATTRIBUTE_TYPE_ValidityCell
#undef CL_JIT_ATTRIBUTE_TYPE_Shape
#undef CL_JIT_ATTRIBUTE_TYPE_JitCodeObject
#undef CL_JIT_OPERAND_TYPE
#undef CL_JIT_OPERAND_TYPE_INNER
#undef CL_JIT_OPERAND_TYPE_Snapshot_None
#undef CL_JIT_OPERAND_TYPE_ProgramValue_Pointer
#undef CL_JIT_OPERAND_TYPE_ProgramValue_F64
#undef CL_JIT_OPERAND_TYPE_ProgramValue_TaggedValue
#undef CL_JIT_JOIN
#undef CL_JIT_JOIN_INNER
    // clang-format on

// Supply a native switch with an IR-specific discriminator while binding each
// typed case to the checked, read-only instruction type named by that case.
// clang-format off
#define CL_JIT_LEVEL_INSTRUCTION_MATCH(instruction, convert_kind)              \
    const auto &cl_jit_instruction_switch_value = (instruction);               \
    convert_kind(cl_jit_instruction_switch_value.kind())

#define CL_JIT_LEVEL_INSTRUCTION_KIND_CASE(name, convert_kind)                 \
    case convert_kind<name##Instruction>():

#define CL_JIT_LEVEL_INSTRUCTION_CASE(name, variable, convert_kind)            \
    case convert_kind<name##Instruction>():                                    \
    if(const name##Instruction variable =                                     \
           cl_jit_instruction_switch_value.as<name##Instruction>();            \
       false)                                                                  \
    {                                                                          \
    }                                                                          \
    else

#define CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE_MEMBER(subkind, convert_kind)     \
    case convert_kind<subkind##Instruction>():

#define CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE(                                 \
    family, variable, convert_kind)                                            \
    CL_JIT_##family##_SUBKINDS(                                                \
        CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE_MEMBER, convert_kind)             \
    if(const family##Instruction variable =                                   \
           cl_jit_instruction_switch_value.as<family##Instruction>();         \
       false)                                                                  \
    {                                                                          \
    }                                                                          \
    else

#define CL_JIT_INSTRUCTION_MATCH(instruction)                                 \
    CL_JIT_LEVEL_INSTRUCTION_MATCH(instruction, instruction_kind)
#define CL_JIT_INSTRUCTION_KIND_CASE(name)                                    \
    CL_JIT_LEVEL_INSTRUCTION_KIND_CASE(name, instruction_kind)
#define CL_JIT_INSTRUCTION_CASE(name, variable)                               \
    CL_JIT_LEVEL_INSTRUCTION_CASE(name, variable, instruction_kind)
#define CL_JIT_INSTRUCTION_FAMILY_CASE(family, variable)                      \
    CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE(family, variable, instruction_kind)

#define CL_JIT_SEMANTIC_INSTRUCTION_MATCH(instruction)                         \
    CL_JIT_LEVEL_INSTRUCTION_MATCH(instruction, semantic_instruction_kind)
#define CL_JIT_SEMANTIC_INSTRUCTION_KIND_CASE(name)                            \
    CL_JIT_LEVEL_INSTRUCTION_KIND_CASE(name, semantic_instruction_kind)
#define CL_JIT_SEMANTIC_INSTRUCTION_CASE(name, variable)                       \
    CL_JIT_LEVEL_INSTRUCTION_CASE(                                             \
        name, variable, semantic_instruction_kind)
#define CL_JIT_SEMANTIC_INSTRUCTION_FAMILY_CASE(family, variable)              \
    CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE(                                      \
        family, variable, semantic_instruction_kind)

#define CL_JIT_CORE_INSTRUCTION_MATCH(instruction)                             \
    CL_JIT_LEVEL_INSTRUCTION_MATCH(instruction, core_instruction_kind)
#define CL_JIT_CORE_INSTRUCTION_KIND_CASE(name)                                \
    CL_JIT_LEVEL_INSTRUCTION_KIND_CASE(name, core_instruction_kind)
#define CL_JIT_CORE_INSTRUCTION_CASE(name, variable)                           \
    CL_JIT_LEVEL_INSTRUCTION_CASE(name, variable, core_instruction_kind)
#define CL_JIT_CORE_INSTRUCTION_FAMILY_CASE(family, variable)                  \
    CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE(                                      \
        family, variable, core_instruction_kind)

#define CL_JIT_MACHINE_SSA_INSTRUCTION_MATCH(instruction)                      \
    CL_JIT_LEVEL_INSTRUCTION_MATCH(instruction, machine_ssa_instruction_kind)
#define CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(name)                         \
    CL_JIT_LEVEL_INSTRUCTION_KIND_CASE(name, machine_ssa_instruction_kind)
#define CL_JIT_MACHINE_SSA_INSTRUCTION_CASE(name, variable)                    \
    CL_JIT_LEVEL_INSTRUCTION_CASE(name, variable, machine_ssa_instruction_kind)
#define CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(family, variable)           \
    CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE(                                      \
        family, variable, machine_ssa_instruction_kind)

#define CL_JIT_MACHINE_INSTRUCTION_MATCH(instruction)                          \
    CL_JIT_LEVEL_INSTRUCTION_MATCH(instruction, machine_instruction_kind)
#define CL_JIT_MACHINE_INSTRUCTION_KIND_CASE(name)                             \
    CL_JIT_LEVEL_INSTRUCTION_KIND_CASE(name, machine_instruction_kind)
#define CL_JIT_MACHINE_INSTRUCTION_CASE(name, variable)                        \
    CL_JIT_LEVEL_INSTRUCTION_CASE(name, variable, machine_instruction_kind)
#define CL_JIT_MACHINE_INSTRUCTION_FAMILY_CASE(family, variable)               \
    CL_JIT_LEVEL_INSTRUCTION_FAMILY_CASE(                                      \
        family, variable, machine_instruction_kind)

    // clang-format on

    class TerminatorInstruction
    {
    public:
        using BlockSuccessorEdges = absl::InlinedVector<BlockEdge *, 2>;

        explicit TerminatorInstruction(Instruction instruction)
            : instruction_(instruction)
        {
            assert(instruction_.is_block_terminator());
        }

        InstructionKind kind() const { return instruction_.kind(); }
        BlockSuccessorEdges block_successor_edges() const;

    private:
        Instruction instruction_;
    };

    template <typename Visitor>
    void visit_operand_references(const Instruction &instruction,
                                  Visitor &&visitor)
    {
        const InstructionFamilyMetadata &metadata =
            instruction_kind_metadata(instruction.kind());
        assert(instruction.operands_are_indirect() ==
               metadata.operands_are_indirect);

        size_t slot_index = 0;
        assert(instruction.operand_count() >= metadata.fixed_operand_count);
        uint32_t variable_count =
            instruction.operand_count() - metadata.fixed_operand_count;
        uint32_t operand_index = 0;

        auto next_operand_word = [&] {
            assert(operand_index < instruction.operand_count());
            if(instruction.operands_are_indirect())
            {
                return instruction.operand_word(operand_index++);
            }
            ++operand_index;
            return instruction.slot(slot_index++);
        };

        auto visit_program_value =
            [&](uint32_t index, uint32_t word,
                ValueRepresentationRequirement representation) {
                visitor(index, OperandClass::ProgramValue, representation,
                        InstructionId(static_cast<uint32_t>(word)));
            };
        auto visit_snapshot = [&](uint32_t index, uint32_t word) {
            visitor(index, OperandClass::Snapshot,
                    ValueRepresentationRequirement::Any,
                    InstructionId(static_cast<uint32_t>(word)));
        };

        switch(instruction.kind())
        {
#define CL_JIT_IR_LEVELS(...)
#define CL_JIT_RESULT(...)
#define CL_JIT_EFFECT_BOUNDS(...)
#define CL_JIT_VISIT_FIXED_OPERAND(name, operand_class, representation)        \
    ([&] {                                                                     \
        uint32_t current_operand_index = operand_index;                        \
        uint32_t word = next_operand_word();                                   \
        if constexpr(OperandClass::operand_class ==                            \
                     OperandClass::ProgramValue)                               \
        {                                                                      \
            visit_program_value(current_operand_index, word,                   \
                                operand_representation_requirement<            \
                                    OperandClass::operand_class,               \
                                    ValueRepresentation::representation>());   \
        }                                                                      \
        else                                                                   \
        {                                                                      \
            visit_snapshot(current_operand_index, word);                       \
        }                                                                      \
    }());
#define CL_JIT_VISIT_VARIADIC_OPERAND(name, operand_class, representation)     \
    ([&] {                                                                     \
        for(uint32_t index = 0; index < variable_count; ++index)               \
        {                                                                      \
            uint32_t current_operand_index = operand_index;                    \
            uint32_t word = next_operand_word();                               \
            if constexpr(OperandClass::operand_class ==                        \
                         OperandClass::ProgramValue)                           \
            {                                                                  \
                visit_program_value(                                           \
                    current_operand_index, word,                               \
                    operand_representation_requirement<                        \
                        OperandClass::operand_class,                           \
                        ValueRepresentation::representation>());               \
            }                                                                  \
            else                                                               \
            {                                                                  \
                visit_snapshot(current_operand_index, word);                   \
            }                                                                  \
        }                                                                      \
    }());
#define CL_JIT_VISIT_PROGRAM_VALUES(name, role)                                \
    ([&] {                                                                     \
        for(uint32_t index = 0; index < variable_count; ++index)               \
        {                                                                      \
            uint32_t current_operand_index = operand_index;                    \
            visit_program_value(current_operand_index, next_operand_word(),    \
                                ValueRepresentationRequirement::Any);          \
        }                                                                      \
    }());
#define CL_JIT_VISIT_INSTRUCTION_SUBKIND(subkind, family, operands)            \
    case InstructionKind::subkind:                                             \
        operands(CL_JIT_VISIT_FIXED_OPERAND, CL_JIT_VISIT_VARIADIC_OPERAND,    \
                 CL_JIT_VISIT_PROGRAM_VALUES)                                  \
            assert(operand_index == instruction.operand_count());              \
        return;
#define CL_JIT_INSTRUCTION_FAMILY(name, ir_levels, result, effects, operands,  \
                                  attributes, subkinds)                        \
    subkinds(CL_JIT_VISIT_INSTRUCTION_SUBKIND, name, operands)
#define CL_JIT_INSTRUCTION(name, ir_levels, result, effects, operands,         \
                           attributes)                                         \
    CL_JIT_VISIT_INSTRUCTION_SUBKIND(name, name, operands)
#include "jit/instruction.def"
#undef CL_JIT_INSTRUCTION
#undef CL_JIT_INSTRUCTION_FAMILY
#undef CL_JIT_VISIT_INSTRUCTION_SUBKIND
#undef CL_JIT_VISIT_PROGRAM_VALUES
#undef CL_JIT_VISIT_VARIADIC_OPERAND
#undef CL_JIT_VISIT_FIXED_OPERAND
#undef CL_JIT_EFFECT_BOUNDS
#undef CL_JIT_RESULT
#undef CL_JIT_IR_LEVELS
        }
        assert(false);
    }

}  // namespace cl::jit

#endif  // CL_JIT_INSTRUCTION_H
