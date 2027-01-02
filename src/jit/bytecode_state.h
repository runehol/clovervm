#ifndef CL_JIT_BYTECODE_STATE_H
#define CL_JIT_BYTECODE_STATE_H

#include "bytecode/bytecode_instruction.h"
#include "bytecode/code_object.h"
#include "runtime/fatal.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    class BytecodeStateOrder
    {
    public:
        static constexpr size_t AccumulatorPosition = 0;
        static constexpr size_t FirstFramePosition = 1;

        explicit BytecodeStateOrder(const CodeObject &code_object)
            : code_object_(&code_object),
              n_parameters_(code_object.function_signature.n_parameters),
              n_locals_(code_object.n_locals),
              n_temporaries_(code_object.n_temporaries),
              highest_frame_offset_(FrameHeaderCompiledReturnPcOffset +
                                    int32_t(n_parameters_)),
              lowest_frame_offset_(
                  (n_locals_ + n_temporaries_) == 0
                      ? 0
                      : local_register(n_locals_ + n_temporaries_ - 1))
        {
        }

        size_t size() const { return FirstFramePosition + frame_slot_count(); }

        // Only snapshots carry the interpreter continuation pair.
        size_t continuation_position() const { return size(); }
        size_t saved_operand_position() const { return size() + 1; }
        size_t snapshot_size() const { return size() + 2; }

        CodeObject *code_object() const
        {
            return const_cast<CodeObject *>(code_object_);
        }

        size_t frame_slot_count() const
        {
            return size_t(n_parameters_) + FrameAboveFpSlots + n_locals_ +
                   n_temporaries_;
        }

        int32_t highest_frame_offset() const { return highest_frame_offset_; }

        int32_t lowest_frame_offset() const { return lowest_frame_offset_; }

        int32_t frame_offset_at(size_t position) const
        {
            if(position < FirstFramePosition || position >= size())
            {
                fatal("JIT bytecode state position is not a stack slot");
            }
            // Only the machine record survives in compiled code. Side exits
            // reconstruct the four interpreter-only words after moving spills.
            int32_t offset =
                highest_frame_offset_ - int32_t(position - FirstFramePosition);
            return offset < 0 ? offset - FrameBelowFpSlots : offset;
        }

        size_t position_for_frame_offset(int32_t frame_offset) const
        {
            if(frame_offset > highest_frame_offset_ ||
               frame_offset < lowest_frame_offset_ ||
               (frame_offset < 0 && frame_offset > local_register(0)))
            {
                fatal("JIT bytecode frame offset is outside the state order");
            }
            return FirstFramePosition +
                   size_t(highest_frame_offset_ - frame_offset -
                          (frame_offset < 0 ? FrameBelowFpSlots : 0));
        }

        size_t position_for(BytecodeValueLocation location) const
        {
            if(location.kind == BytecodeValueLocationKind::Accumulator)
            {
                if(location.frame_offset != 0)
                {
                    fatal("JIT bytecode accumulator location has a nonzero "
                          "frame offset");
                }
                return AccumulatorPosition;
            }
            if(location.kind != BytecodeValueLocationKind::StackSlot)
            {
                fatal("JIT bytecode value location has an invalid kind");
            }
            return position_for_frame_offset(location.frame_offset);
        }

        bool is_temporary(BytecodeValueLocation location) const
        {
            return location.is_stack_slot() &&
                   location.frame_offset >= lowest_frame_offset_ &&
                   location.frame_offset <= local_register(n_locals_);
        }

        uint32_t temporary_index(BytecodeValueLocation location) const
        {
            assert(is_temporary(location));
            return uint32_t(local_register(0) - location.frame_offset) -
                   n_locals_;
        }

        size_t first_temporary_position() const
        {
            return size() - n_temporaries_;
        }

        uint32_t n_parameters() const { return n_parameters_; }
        uint32_t n_locals() const { return n_locals_; }
        uint32_t n_temporaries() const { return n_temporaries_; }

    private:
        const CodeObject *code_object_;
        uint32_t n_parameters_;
        uint32_t n_locals_;
        uint32_t n_temporaries_;
        int32_t highest_frame_offset_;
        int32_t lowest_frame_offset_;
    };

    template <typename Ref> class BytecodeStateTracker;

    template <typename Ref> class BytecodeState
    {
    public:
        BytecodeState(const BytecodeState &) = default;
        BytecodeState &operator=(const BytecodeState &) = default;
        BytecodeState(BytecodeState &&) = default;
        BytecodeState &operator=(BytecodeState &&) = default;

    private:
        friend class BytecodeStateTracker<Ref>;

        explicit BytecodeState(std::span<const Ref> values)
            : values_(values.begin(), values.end())
        {
        }

        explicit BytecodeState(std::vector<Ref> values)
            : values_(std::move(values))
        {
        }

        std::vector<Ref> values_;
    };

    template <typename Ref> class BytecodeStateTracker
    {
    public:
        explicit BytecodeStateTracker(const CodeObject &code_object)
            : order_(code_object)
        {
        }

        BytecodeState<Ref> make_entry_state(std::span<const Ref> parameters,
                                            std::span<const Ref> frame_header,
                                            Ref incoming_accumulator,
                                            Ref local_not_present,
                                            Ref unavailable) const
        {
            if(parameters.size() != order_.n_parameters())
            {
                fatal("JIT bytecode entry state has the wrong parameter "
                      "count");
            }
            if(frame_header.size() != FrameAboveFpSlots)
            {
                fatal("JIT bytecode entry state has the wrong frame-header "
                      "size");
            }

            std::vector<Ref> values(order_.size(), unavailable);
            values[BytecodeStateOrder::AccumulatorPosition] =
                incoming_accumulator;
            for(uint32_t index = 0; index < order_.n_parameters(); ++index)
            {
                values[order_.position_for_frame_offset(
                    parameter_register(index))] = parameters[index];
            }
            for(int32_t frame_offset = FrameHeaderPreviousFpOffset;
                frame_offset <= FrameHeaderCompiledReturnPcOffset;
                ++frame_offset)
            {
                values[order_.position_for_frame_offset(frame_offset)] =
                    frame_header[size_t(frame_offset -
                                        FrameHeaderPreviousFpOffset)];
            }
            for(uint32_t index = 0; index < order_.n_locals(); ++index)
            {
                values[order_.position_for_frame_offset(
                    local_register(index))] = local_not_present;
            }
            return BytecodeState<Ref>(std::move(values));
        }

        BytecodeState<Ref>
        make_state_from_block_parameters(std::span<const Ref> parameters) const
        {
            if(parameters.size() != order_.size())
            {
                fatal("JIT bytecode block state has the wrong parameter "
                      "count");
            }
            return BytecodeState<Ref>(parameters);
        }

        Ref value_at(const BytecodeState<Ref> &state,
                     BytecodeValueLocation location) const
        {
            require_compatible_state(state);
            return state.values_[order_.position_for(location)];
        }

        std::vector<Ref>
        read(const BytecodeState<Ref> &state,
             std::span<const BytecodeValueLocation> sources) const
        {
            require_compatible_state(state);
            std::vector<Ref> values;
            values.reserve(sources.size());
            for(BytecodeValueLocation source: sources)
            {
                values.push_back(state.values_[order_.position_for(source)]);
            }
            return values;
        }

        void write(BytecodeState<Ref> &state,
                   std::span<const BytecodeValueLocation> destinations,
                   std::span<const Ref> results) const
        {
            require_compatible_state(state);
            if(destinations.size() != results.size())
            {
                fatal("JIT bytecode state write has mismatched destination "
                      "and result counts");
            }
            for(size_t index = 0; index < destinations.size(); ++index)
            {
                state.values_[order_.position_for(destinations[index])] =
                    results[index];
            }
        }

        void replace_value(BytecodeState<Ref> &state, Ref original,
                           Ref replacement) const
        {
            require_compatible_state(state);
            for(Ref &value: state.values_)
            {
                if(value == original)
                {
                    value = replacement;
                }
            }
        }

        std::span<const Ref> values(const BytecodeState<Ref> &state) const
        {
            require_compatible_state(state);
            return state.values_;
        }

        std::vector<Ref> snapshot_values(const BytecodeState<Ref> &state,
                                         Ref not_present) const
        {
            return capture(state, not_present, not_present);
        }

        std::vector<Ref>
        operator_snapshot_values(const BytecodeState<Ref> &state, Ref result,
                                 Ref resume_index) const
        {
            Ref saved = value_at(state, BytecodeValueLocation::accumulator());
            auto captured = capture(state, resume_index, saved);
            captured[BytecodeStateOrder::AccumulatorPosition] = result;
            return captured;
        }

        std::span<const Ref> prefix(const BytecodeState<Ref> &state,
                                    size_t size) const
        {
            require_compatible_state(state);
            if(size > order_.size())
            {
                fatal("JIT bytecode state prefix is too large");
            }
            return std::span<const Ref>(state.values_).first(size);
        }

        std::span<const Ref>
        block_arguments(const BytecodeState<Ref> &state) const
        {
            return values(state);
        }

        size_t block_parameter_count() const { return order_.size(); }

        const BytecodeStateOrder &order() const { return order_; }
        uint32_t n_parameters() const { return order_.n_parameters(); }
        uint32_t n_locals() const { return order_.n_locals(); }
        uint32_t n_temporaries() const { return order_.n_temporaries(); }

    private:
        std::vector<Ref> capture(const BytecodeState<Ref> &state,
                                 Ref continuation, Ref saved_operand) const
        {
            auto ordinary = values(state);
            std::vector<Ref> captured;
            captured.reserve(order_.snapshot_size());
            captured.insert(captured.end(), ordinary.begin(), ordinary.end());
            captured.push_back(continuation);
            captured.push_back(saved_operand);
            return captured;
        }

        void require_compatible_state(const BytecodeState<Ref> &state) const
        {
            if(state.values_.size() != order_.size())
            {
                fatal("JIT bytecode state has incompatible dimensions");
            }
        }

        BytecodeStateOrder order_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_BYTECODE_STATE_H
