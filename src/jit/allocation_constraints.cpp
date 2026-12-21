#include "jit/allocation_constraints.h"

#include "jit/compilation_storage.h"
#include "runtime/fatal.h"

#include <array>
#include <cstddef>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        void require_constraint(bool condition, const char *message)
        {
            if(!condition)
            {
                fatal(message);
            }
        }

        bool requirement_matches(LocationRequirement requirement,
                                 RegisterClass expected_class)
        {
            switch(requirement.kind())
            {
                case LocationRequirement::Kind::AnyLocation:
                    return true;
                case LocationRequirement::Kind::AnyRegister:
                    return requirement.register_class() == expected_class;
                case LocationRequirement::Kind::FixedLocation:
                    {
                        PhysicalLocation location =
                            requirement.fixed_location();
                        return location.is_stack() ||
                               location.reg().register_class() ==
                                   expected_class;
                    }
                case LocationRequirement::Kind::FixedOperandCopy:
                    return requirement.fixed_operand_copy_register()
                               .register_class() == expected_class;
                case LocationRequirement::Kind::SameAsInput:
                    return true;
            }
            return false;
        }

        std::optional<PhysicalRegister>
        fixed_register_for(LocationRequirement requirement)
        {
            if(requirement.kind() == LocationRequirement::Kind::FixedLocation)
            {
                PhysicalLocation location = requirement.fixed_location();
                if(location.is_register())
                {
                    return location.reg();
                }
            }
            return std::nullopt;
        }

        std::optional<PhysicalRegister>
        fixed_input_register_for(LocationRequirement requirement)
        {
            if(requirement.kind() ==
               LocationRequirement::Kind::FixedOperandCopy)
            {
                return requirement.fixed_operand_copy_register();
            }
            return fixed_register_for(requirement);
        }
    }  // namespace

    ProgramValueUseConstraint::ProgramValueUseConstraint(
        uint32_t operand_index, AccessTiming timing,
        LocationRequirement requirement)
        : operand_index(operand_index), timing(timing), requirement(requirement)
    {
        require_constraint(
            requirement.kind() != LocationRequirement::Kind::SameAsInput,
            "a JIT input cannot have a SameAsInput location requirement");
    }

    TemporaryConstraint::TemporaryConstraint(LocationRequirement requirement)
        : requirement(requirement)
    {
        require_constraint(requirement.kind() !=
                               LocationRequirement::Kind::AnyLocation,
                           "a JIT temporary cannot accept any location");
        require_constraint(
            requirement.kind() != LocationRequirement::Kind::SameAsInput,
            "a JIT temporary cannot have a SameAsInput location requirement");
        require_constraint(requirement.kind() !=
                               LocationRequirement::Kind::FixedOperandCopy,
                           "a JIT temporary cannot have a FixedOperandCopy "
                           "location requirement");
        require_constraint(requirement.kind() !=
                                   LocationRequirement::Kind::FixedLocation ||
                               requirement.fixed_location().is_register(),
                           "a JIT temporary requires a register location");
    }

    RegisterClass
    register_class_for_representation(ValueRepresentation representation)
    {
        switch(representation)
        {
            case ValueRepresentation::TaggedValue:
            case ValueRepresentation::Pointer:
                return RegisterClass::GPR;
            case ValueRepresentation::F64:
                return RegisterClass::SIMD;
            case ValueRepresentation::None:
            case ValueRepresentation::Count:
                break;
        }
        fatal("JIT value representation has no register class");
    }

    ProgramValueUseConstraint
    default_program_value_use_constraint(uint32_t operand_index,
                                         ValueRepresentation representation)
    {
        return ProgramValueUseConstraint(
            operand_index, AccessTiming::Early,
            LocationRequirement::any_register(
                register_class_for_representation(representation)));
    }

    ResultConstraint
    default_result_constraint(ValueRepresentation representation)
    {
        return ResultConstraint{
            AccessTiming::Late,
            LocationRequirement::any_register(
                register_class_for_representation(representation))};
    }

    AllocationConstraints::AllocationConstraints(
        std::vector<RegisterClassDefinition> register_classes,
        std::vector<InstructionAllocationConstraints> instruction_overrides)
        : register_classes_(std::move(register_classes)),
          instruction_overrides_(std::move(instruction_overrides))
    {
        std::array<bool, static_cast<size_t>(RegisterClass::Count)> seen{};
        for(const RegisterClassDefinition &definition: register_classes_)
        {
            size_t index = static_cast<size_t>(definition.register_class());
            require_constraint(!seen[index],
                               "duplicate JIT register class definition");
            seen[index] = true;
        }
        require_constraint(register_classes_.size() == seen.size(),
                           "missing JIT register class definition");
    }

    const RegisterClassDefinition &
    AllocationConstraints::register_class(RegisterClass cls) const
    {
        for(const auto &definition: register_classes_)
        {
            if(definition.register_class() == cls)
                return definition;
        }
        fatal("invalid JIT register class");
    }

    InstructionAllocationConstraints::InstructionAllocationConstraints(
        Instruction instruction,
        std::vector<ProgramValueUseConstraint> input_overrides,
        std::optional<ResultConstraint> result_override,
        std::vector<TemporaryConstraint> temporaries, RegisterSet clobbers,
        CallLocalSpillPolicy call_local_spill_policy)
        : instruction_(instruction.id()),
          input_overrides_(std::move(input_overrides)),
          result_override_(std::move(result_override)),
          temporaries_(std::move(temporaries)), clobbers_(clobbers),
          call_local_spill_policy_(call_local_spill_policy)
    {
#ifndef NDEBUG
        validate(*instruction.storage());
#endif
    }

    void InstructionAllocationConstraints::validate(
        const CompilationStorage &storage) const
    {
        Instruction instruction = storage.instruction(instruction_);

        struct OperandInfo
        {
            OperandClass operand_class;
            ValueRepresentation representation;
            bool has_override = false;
        };

        std::vector<OperandInfo> operands;
        operands.reserve(instruction.operand_count());
        visit_operand_references(
            instruction,
            [&](uint32_t operand_index, OperandClass operand_class,
                ValueRepresentationRequirement required_representation,
                InstructionId definition) {
                require_constraint(operand_index == operands.size(),
                                   "JIT operand traversal is not contiguous");
                ValueRepresentation representation =
                    operand_class == OperandClass::ProgramValue
                        ? storage.instruction(definition).value_representation()
                        : ValueRepresentation::None;
                require_constraint(
                    operand_class != OperandClass::ProgramValue ||
                        representation_matches(required_representation,
                                               representation),
                    "JIT operand has an incompatible value representation");
                operands.push_back({operand_class, representation, false});
            });

        if(instruction_kind_metadata(instruction.kind())
               .result_definition_kind == ResultDefinitionKind::ForwardingDef)
        {
            require_constraint(
                !result_override_.has_value(),
                "JIT forwarding definition has a result override");
        }

        for(const ProgramValueUseConstraint &input: input_overrides_)
        {
            require_constraint(input.operand_index < operands.size(),
                               "JIT input constraint names no operand");
            OperandInfo &operand = operands[input.operand_index];
            require_constraint(
                operand.operand_class == OperandClass::ProgramValue &&
                    operand.representation != ValueRepresentation::None,
                "JIT input constraint does not name an allocatable "
                "ProgramValue operand");
            require_constraint(
                !operand.has_override,
                "JIT ProgramValue operand has duplicate input overrides");
            operand.has_override = true;
            require_constraint(
                requirement_matches(
                    input.requirement,
                    register_class_for_representation(operand.representation)),
                "JIT input requirement has the wrong register class");
        }

        if(result_override_.has_value())
        {
            require_constraint(
                instruction.result_class() == ResultClass::ProgramValue,
                "non-ProgramValue JIT instruction cannot have a result "
                "override");
            LocationRequirement requirement = result_override_->requirement;
            require_constraint(requirement.kind() !=
                                   LocationRequirement::Kind::AnyLocation,
                               "a JIT result cannot accept any location");
            require_constraint(requirement.kind() !=
                                   LocationRequirement::Kind::FixedOperandCopy,
                               "a JIT result cannot have a FixedOperandCopy "
                               "location requirement");
            RegisterClass result_class = register_class_for_representation(
                instruction.value_representation());
            require_constraint(
                requirement_matches(requirement, result_class),
                "JIT result requirement has the wrong register class");

            if(requirement.kind() == LocationRequirement::Kind::SameAsInput)
            {
                uint32_t input_index = requirement.input_index();
                require_constraint(
                    input_index < operands.size() &&
                        operands[input_index].operand_class ==
                            OperandClass::ProgramValue &&
                        operands[input_index].representation !=
                            ValueRepresentation::None,
                    "SameAsInput names no allocatable ProgramValue operand");
                require_constraint(
                    operands[input_index].representation ==
                        instruction.value_representation(),
                    "SameAsInput names an operand with a different value "
                    "representation");
            }
        }

        for(const TemporaryConstraint &temporary: temporaries_)
        {
            std::optional<PhysicalRegister> fixed =
                fixed_register_for(temporary.requirement);
            require_constraint(!fixed.has_value() ||
                                   !clobbers_.contains(*fixed),
                               "JIT clobber collides with a fixed temporary");
        }

        for(const ProgramValueUseConstraint &input: input_overrides_)
        {
            if(input.requirement.kind() ==
               LocationRequirement::Kind::FixedOperandCopy)
            {
                require_constraint(input.timing == AccessTiming::Early,
                                   "a FixedOperandCopy must be an Early input");
                require_constraint(
                    clobbers_.contains(
                        input.requirement.fixed_operand_copy_register()),
                    "a FixedOperandCopy destination must be clobbered after "
                    "its use");
            }
            std::optional<PhysicalRegister> fixed =
                fixed_input_register_for(input.requirement);
            if(input.timing == AccessTiming::Late && fixed.has_value())
            {
                require_constraint(
                    !clobbers_.contains(*fixed),
                    "JIT clobber collides with a fixed late input");
            }
        }

        if(result_override_.has_value())
        {
            std::optional<PhysicalRegister> fixed =
                fixed_register_for(result_override_->requirement);
            if(result_override_->requirement.kind() ==
               LocationRequirement::Kind::SameAsInput)
            {
                uint32_t input_index =
                    result_override_->requirement.input_index();
                for(const ProgramValueUseConstraint &input: input_overrides_)
                {
                    if(input.operand_index == input_index)
                    {
                        fixed = fixed_register_for(input.requirement);
                        break;
                    }
                }
            }
            require_constraint(!fixed.has_value() ||
                                   !clobbers_.contains(*fixed),
                               "JIT clobber collides with a fixed result");
        }
    }

}  // namespace cl::jit
