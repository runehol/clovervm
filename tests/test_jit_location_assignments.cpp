#include "jit/graph_builder.h"
#include "jit/location_assignments.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

namespace cl::jit
{
    TEST(JitLocationAssignments, StoresProgramValuesAndTemporaries)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        MovInstruction move = builder.emplace_instruction<MovInstruction>(
            entry, TaggedValueRef(parameter));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        builder.finalize();

        PhysicalRegister x0(RegisterClass::GPR, 0);
        PhysicalRegister x1(RegisterClass::GPR, 1);
        LocationAssignmentsBuilder locations;
        locations.assign(ProgramValueRef(parameter), PhysicalLocation::reg(x0));
        locations.assign(move, 0, PhysicalLocation::reg(x1));

        LocationAssignments result = std::move(locations).finalize();

        EXPECT_TRUE(result.contains(ProgramValueRef(parameter)));
        EXPECT_EQ(x0, result.location_for(ProgramValueRef(parameter)).reg());
        EXPECT_TRUE(result.contains(move, 0));
        EXPECT_EQ(x1, result.location_for(move, 0).reg());
        EXPECT_FALSE(result.contains(ProgramValueRef(move)));
        EXPECT_FALSE(result.contains(move, 1));
    }

}  // namespace cl::jit
