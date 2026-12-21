#ifndef CL_JIT_LOCATION_ASSIGNMENTS_H
#define CL_JIT_LOCATION_ASSIGNMENTS_H

#include "jit/graph_rewriter.h"
#include "jit/physical_location.h"

#include <absl/container/flat_hash_map.h>

#include <cstddef>
#include <utility>

namespace cl::jit
{
    class LocationAssignmentsBuilder;

    class LocationAssignments
    {
    public:
        bool contains(ProgramValueRef value) const
        {
            return program_values_.contains(value.instruction_id());
        }

        bool contains(Instruction instruction, size_t temporary_index) const
        {
            return temporaries_.contains({instruction.id(), temporary_index});
        }

        PhysicalLocation location_for(ProgramValueRef value) const
        {
            return location_for(value.instruction_id());
        }

        PhysicalLocation location_for(InstructionId id) const
        {
            return program_values_.at(id);
        }

        PhysicalLocation location_for(Instruction instruction,
                                      size_t temporary_index) const
        {
            return location_for(instruction.id(), temporary_index);
        }

        PhysicalLocation location_for(InstructionId id,
                                      size_t temporary_index) const
        {
            return temporaries_.at({id, temporary_index});
        }

    private:
        friend class LocationAssignmentsBuilder;

        using ProgramValueMap =
            absl::flat_hash_map<InstructionId, PhysicalLocation>;
        using TemporaryKey = std::pair<InstructionId, size_t>;
        using TemporaryMap =
            absl::flat_hash_map<TemporaryKey, PhysicalLocation>;

        LocationAssignments(ProgramValueMap program_values,
                            TemporaryMap temporaries)
            : program_values_(std::move(program_values)),
              temporaries_(std::move(temporaries))
        {
        }

        ProgramValueMap program_values_;
        TemporaryMap temporaries_;
    };

    class LocationAssignmentsBuilder
    {
    public:
        void assign(ProgramValueRef value, PhysicalLocation location)
        {
            assign(value.instruction_id(), location);
        }

        void assign(InstructionId id, PhysicalLocation location)
        {
            program_values_.insert_or_assign(id, location);
        }

        void assign(Instruction instruction, size_t temporary_index,
                    PhysicalLocation location)
        {
            assign(instruction.id(), temporary_index, location);
        }

        void assign(InstructionId id, size_t temporary_index,
                    PhysicalLocation location)
        {
            temporaries_.insert_or_assign({id, temporary_index}, location);
        }

        LocationAssignments finalize() &&
        {
            return LocationAssignments(std::move(program_values_),
                                       std::move(temporaries_));
        }
        LocationAssignments
        finalize(const NormalizationRemapping &normalization) &&;

    private:
        LocationAssignments::ProgramValueMap program_values_;
        LocationAssignments::TemporaryMap temporaries_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_LOCATION_ASSIGNMENTS_H
