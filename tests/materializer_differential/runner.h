#ifndef CL_MATERIALIZER_DIFFERENTIAL_RUNNER_H
#define CL_MATERIALIZER_DIFFERENTIAL_RUNNER_H

#include "format.h"

#include <absl/container/flat_hash_map.h>

#include <cstdint>
#include <string>

namespace cl::jit::differential
{
    struct FixtureInput;

    class FixtureSchedule
    {
    public:
        materializer::TransferSequence entry(const Block *block) const;
        materializer::TransferSequence before(InstructionId id) const;
        materializer::TransferSequence exit(const Block *block) const;
        materializer::TransferSequence edge(const BlockEdge *edge) const;

    private:
        friend FixtureInput build_input(CompilationSession &, const Fixture &);

        absl::flat_hash_map<const Block *, const FixtureBlock *> blocks_;
        absl::flat_hash_map<InstructionId, const Sequence *> before_;
        absl::flat_hash_map<const BlockEdge *, const Sequence *> edges_;
    };

    static_assert(
        TransferScheduleFor<FixtureSchedule, materializer::TransferSequence>);

    struct FixtureInput
    {
        ControlFlowGraph *graph;
        FixtureSchedule schedule;
        // Includes original terminators. Synthetic parameters have no fixture
        // ID.
        absl::flat_hash_map<InstructionId, uint64_t> instruction_ids;
    };

    // The session owns the graph. Keep the decoded fixture alive and unchanged
    // while using the schedule or any phase spans returned by its queries.
    FixtureInput build_input(CompilationSession &session,
                             const Fixture &fixture);
    FixtureInput build_input(CompilationSession &, const Fixture &&) = delete;

    std::string serialize_result(const Fixture &fixture,
                                 const FixtureInput &input,
                                 const MaterializedCFG &output);
    std::string run_fixture(ThreadState &thread, const Fixture &fixture);
}  // namespace cl::jit::differential

#endif  // CL_MATERIALIZER_DIFFERENTIAL_RUNNER_H
