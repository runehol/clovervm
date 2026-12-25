#ifndef CL_JIT_ALLOCATION_CONSTRAINTS_H
#define CL_JIT_ALLOCATION_CONSTRAINTS_H

#include "jit/allocation_target.h"
#include "jit/allocation_type.h"
#include "jit/instruction.h"
#include "jit/physical_location.h"
#include "jit/register_preference.h"
#include "runtime/fatal.h"

#include <cassert>
#include <optional>
#include <utility>
#include <vector>

namespace cl::jit
{
    enum class AccessTiming : uint8_t
    {
        Early,
        Late,
    };

    class LocationRequirement
    {
    public:
        enum class Kind : uint8_t
        {
            AnyLocation,
            AnyRegister,
            FixedLocation,
            FixedOperandCopy,
            SameAsInput,
        };

        static LocationRequirement
        any_location(RegisterPreference preference = RegisterPreference::None)
        {
            return LocationRequirement(preference);
        }
        static LocationRequirement any_register(RegisterClass register_class)
        {
            return LocationRequirement(register_class);
        }
        static LocationRequirement fixed(PhysicalLocation location)
        {
            return LocationRequirement(location);
        }
        static LocationRequirement fixed_operand_copy(PhysicalRegister reg)
        {
            return LocationRequirement(reg);
        }
        static LocationRequirement same_as_input(uint32_t operand_index)
        {
            return LocationRequirement(operand_index);
        }

        Kind kind() const { return kind_; }
        RegisterPreference register_preference() const
        {
            assert(kind_ == Kind::AnyLocation);
            return preference_;
        }
        RegisterClass register_class() const
        {
            assert(kind_ == Kind::AnyRegister);
            return register_class_;
        }
        PhysicalLocation fixed_location() const
        {
            assert(kind_ == Kind::FixedLocation);
            return location_;
        }
        PhysicalRegister fixed_operand_copy_register() const
        {
            assert(kind_ == Kind::FixedOperandCopy);
            return copy_register_;
        }
        uint32_t input_index() const
        {
            assert(kind_ == Kind::SameAsInput);
            return input_index_;
        }

    private:
        explicit LocationRequirement(RegisterPreference preference)
            : kind_(Kind::AnyLocation), preference_(preference)
        {
        }
        explicit LocationRequirement(RegisterClass register_class)
            : kind_(Kind::AnyRegister), register_class_(register_class)
        {
            if(register_class >= RegisterClass::Count)
            {
                fatal("invalid register class requirement");
            }
        }
        explicit LocationRequirement(PhysicalLocation location)
            : kind_(Kind::FixedLocation), location_(location)
        {
        }
        explicit LocationRequirement(PhysicalRegister reg)
            : kind_(Kind::FixedOperandCopy), copy_register_(reg)
        {
        }
        explicit LocationRequirement(uint32_t operand_index)
            : kind_(Kind::SameAsInput), input_index_(operand_index)
        {
        }

        Kind kind_;
        union
        {
            RegisterPreference preference_;
            RegisterClass register_class_;
            PhysicalLocation location_;
            PhysicalRegister copy_register_;
            uint32_t input_index_;
        };
    };

    struct ProgramValueUseConstraint
    {
        ProgramValueUseConstraint(uint32_t operand_index, AccessTiming timing,
                                  LocationRequirement requirement);

        uint32_t operand_index;
        AccessTiming timing;
        LocationRequirement requirement;
    };

    struct ResultConstraint
    {
        AccessTiming timing;
        LocationRequirement requirement;
    };

    struct TemporaryConstraint
    {
        explicit TemporaryConstraint(LocationRequirement requirement);

        LocationRequirement requirement;
    };

    enum class CallLocalSpillPolicy : uint8_t
    {
        Disallow,
        Allow,
    };

    class InstructionAllocationConstraints
    {
    public:
        InstructionAllocationConstraints(
            Instruction instruction,
            std::vector<ProgramValueUseConstraint> input_overrides = {},
            std::optional<ResultConstraint> result_override = std::nullopt,
            std::vector<TemporaryConstraint> temporaries = {},
            RegisterSet clobbers = {},
            CallLocalSpillPolicy call_local_spill_policy =
                CallLocalSpillPolicy::Disallow);

        void validate(const CompilationStorage &storage) const;

        InstructionId instruction_id() const { return instruction_; }

        const std::vector<ProgramValueUseConstraint> &input_overrides() const
        {
            return input_overrides_;
        }

        const std::optional<ResultConstraint> &result_override() const
        {
            return result_override_;
        }

        const std::vector<TemporaryConstraint> &temporaries() const
        {
            return temporaries_;
        }

        const RegisterSet &clobbers() const { return clobbers_; }
        CallLocalSpillPolicy call_local_spill_policy() const
        {
            return call_local_spill_policy_;
        }

    private:
        InstructionId instruction_;
        std::vector<ProgramValueUseConstraint> input_overrides_;
        std::optional<ResultConstraint> result_override_;
        std::vector<TemporaryConstraint> temporaries_;
        RegisterSet clobbers_;
        CallLocalSpillPolicy call_local_spill_policy_;
    };

    class AllocationConstraints
    {
    public:
        AllocationConstraints(
            AllocationTarget target,
            std::vector<InstructionAllocationConstraints> instruction_overrides)
            : target_(std::move(target)),
              instruction_overrides_(std::move(instruction_overrides))
        {
        }

        const AllocationTarget &target() const { return target_; }

        const std::vector<InstructionAllocationConstraints> &
        instruction_overrides() const
        {
            return instruction_overrides_;
        }

    private:
        AllocationTarget target_;
        std::vector<InstructionAllocationConstraints> instruction_overrides_;
    };

    AllocationType
    allocation_type_for_representation(ValueRepresentation representation);
    RegisterClass
    register_class_for_representation(ValueRepresentation representation);
    ProgramValueUseConstraint
    default_program_value_use_constraint(uint32_t operand_index,
                                         ValueRepresentation representation);
    ResultConstraint
    default_result_constraint(ValueRepresentation representation);
    constexpr AccessTiming default_snapshot_use_timing()
    {
        return AccessTiming::Late;
    }

}  // namespace cl::jit

#endif  // CL_JIT_ALLOCATION_CONSTRAINTS_H
