#ifndef CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H
#define CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H

#include "jit/emission_assignments.h"

#include <utility>

namespace cl::jit::test_support
{
    // Hand-built Machine graphs use their own instruction IDs. Keep the
    // assignments and empty overlay alive through emission.
    class HandAssignedLocations
    {
    public:
        explicit HandAssignedLocations(OccurrenceAssignments assignments)
            : assignments_(std::move(assignments))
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
