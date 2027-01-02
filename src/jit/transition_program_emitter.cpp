#include "jit/transition_program_emitter.h"

#include "jit/allocation_constraints.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_storage.h"
#include "jit/parallel_assignment_resolver.h"
#include "jit/side_exit_region.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        class SideExitTransitionEmitter
        {
        public:
            SideExitTransitionEmitter(const CompilationStorage &storage,
                                      const BytecodeStateOrder &state_order,
                                      const SideExitBinding &binding)
                : storage_(&storage), state_order_(&state_order)
            {
                const SideExitRegion &region =
                    storage.side_exit_region(binding.region);
                auto parameters = region.parameter_ids();
                if(binding.arguments.size() != parameters.size())
                {
                    fatal("transition program binding arguments do not match "
                          "side-exit region parameters");
                }
                instructions_ = region.instruction_ids();
                value_locations_.reserve(parameters.size());
                for(size_t index = 0; index < parameters.size(); ++index)
                {
                    value_locations_.emplace(parameters[index],
                                             binding.arguments[index]);
                }
            }

            std::vector<TransitionInstruction> build() &&
            {
                for(InstructionId id: instructions_)
                {
                    Instruction instruction = storage_->instruction(id);
                    switch(instruction.kind())
                    {
                        case InstructionKind::NotPresent:
                            value_locations_.emplace(
                                id, builder_.emplace_not_present());
                            break;
                        case InstructionKind::BoxF64:
                            append_box_f64(instruction.as<BoxF64Instruction>());
                            break;
                        case InstructionKind::ExitToInterpreter:
                            append_exit_to_interpreter(
                                instruction.as<ExitToInterpreterInstruction>());
                            break;
                        default:
                            fatal("unsupported instruction in transition "
                                  "program");
                    }
                }
                return std::move(builder_).finalize();
            }

        private:
            TransitionLocation location_for(ProgramValueRef value) const
            {
                auto found = value_locations_.find(value.instruction_id());
                if(found == value_locations_.end())
                {
                    fatal("transition instruction value has no location");
                }
                return found->second;
            }

            void append_box_f64(BoxF64Instruction box)
            {
                TransitionLocation result =
                    builder_.emplace_box_f64(location_for(box.source()));
                bool inserted =
                    value_locations_.emplace(box.id(), result).second;
                assert(inserted);
                (void)inserted;
            }

            void append_exit_to_interpreter(
                ExitToInterpreterInstruction exit_instruction)
            {
                ProgramValueRefRange captured =
                    exit_instruction.captured_values();
                if(captured.size() != state_order_->snapshot_size())
                {
                    fatal("transition ExitToInterpreter does not match its "
                          "bytecode state order");
                }

                uint32_t next_scratch =
                    std::max(builder_.next_scratch_slot(), uint32_t{1});
                if(next_scratch >
                   static_cast<uint32_t>(std::numeric_limits<int16_t>::max()))
                {
                    fatal("transition program scratch locations are not "
                          "encodable");
                }
                TransitionLocation accumulator_result =
                    TransitionLocation::scratch(0);
                TransitionLocation move_scratch = TransitionLocation::scratch(
                    static_cast<int16_t>(next_scratch));

                std::vector<ParallelAssignment<TransitionLocation>> assignments;
                assignments.reserve(captured.size());
                auto append_assignment = [&](ProgramValueRef value,
                                             TransitionLocation destination) {
                    ValueRepresentation representation =
                        storage_->instruction(value.instruction_id())
                            .value_representation();
                    assignments.push_back(
                        {location_for(value), destination,
                         register_class_for_representation(representation)});
                };

                append_assignment(
                    captured[BytecodeStateOrder::AccumulatorPosition],
                    accumulator_result);
                for(size_t position = BytecodeStateOrder::FirstFramePosition;
                    position < state_order_->size(); ++position)
                {
                    int32_t frame_offset =
                        state_order_->frame_offset_at(position);
                    // The side-exit thunk installs the machine record after
                    // the parallel moves have read all overlapping spills.
                    if(frame_offset == FrameHeaderPreviousFpOffset ||
                       frame_offset == FrameHeaderCompiledReturnPcOffset)
                        continue;
                    if(frame_offset < std::numeric_limits<int16_t>::min() ||
                       frame_offset > std::numeric_limits<int16_t>::max())
                    {
                        fatal("transition frame location is not encodable");
                    }
                    append_assignment(captured[position],
                                      TransitionLocation::stack(
                                          static_cast<int16_t>(frame_offset)));
                }

                // Both continuation destinations can still hold live spills.
                append_assignment(
                    captured[state_order_->continuation_position()],
                    TransitionLocation::stack(FrameHeaderContinuationOffset));
                append_assignment(
                    captured[state_order_->saved_operand_position()],
                    TransitionLocation::stack(FrameHeaderSavedOperandOffset));

                auto ordered = order_parallel_assignments<TransitionLocation>(
                    assignments,
                    [&](RegisterClass,
                        size_t) -> std::optional<TransitionLocation> {
                        return move_scratch;
                    });
                if(!ordered)
                {
                    fatal("transition parallel assignment requires "
                          "unavailable scratch");
                }
                for(const OrderedMove<TransitionLocation> &move:
                    std::move(ordered).value().moves)
                {
                    builder_.emplace_transfer(move.destination,
                                              move.source_location);
                }
                builder_.emplace_resume_interpreter(
                    state_order_->code_object(),
                    exit_instruction.resume_pc_offset());
            }

            const CompilationStorage *storage_;
            const BytecodeStateOrder *state_order_;
            std::span<const InstructionId> instructions_;
            TransitionProgramBuilder builder_;
            absl::flat_hash_map<InstructionId, TransitionLocation>
                value_locations_;
        };
    }  // namespace

    std::vector<TransitionInstruction>
    emit_side_exit_transition_program(const CompilationStorage &storage,
                                      const BytecodeStateOrder &state_order,
                                      const SideExitBinding &binding)
    {
        return SideExitTransitionEmitter(storage, state_order, binding).build();
    }

}  // namespace cl::jit
