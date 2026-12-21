#ifndef CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H
#define CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H

#include "jit/emission_assignments.h"

#include <utility>

namespace cl::jit::test_support
{
    // Hand-built Machine graphs use their own instruction IDs and have
    // no occurrence overrides. Keep both tables alive through emission.
    class HandAssignedLocations
    {
    public:
        explicit HandAssignedLocations(LocationAssignments defaults)
            : assignments_(std::move(defaults))
        {
        }

        EffectiveAssignments effective() const &
        {
            return EffectiveAssignments(assignments_, overlay_);
        }
        EffectiveAssignments effective() const && = delete;

    private:
        OccurrenceAssignments assignments_;
        InstructionIdOverlay overlay_;
    };
}  // namespace cl::jit::test_support

#endif  // CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H
