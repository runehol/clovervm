#include "jit/transition_executor.h"

#include "builtin_types/float.h"
#include "bytecode/code_object.h"
#include "runtime/fatal.h"
#include "runtime/thread_state.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace cl::jit
{
    namespace
    {
        static_assert(sizeof(Value) == sizeof(uint64_t));

        uint64_t load_stack_word(Value *frame_pointer, int16_t offset)
        {
            uint64_t result;
            std::memcpy(&result, frame_pointer + offset, sizeof(result));
            return result;
        }

        void store_stack_word(Value *frame_pointer, int16_t offset,
                              uint64_t value)
        {
            std::memcpy(frame_pointer + offset, &value, sizeof(value));
        }

        Value value_from_word(uint64_t word)
        {
            Value result;
            std::memcpy(&result, &word, sizeof(result));
            return result;
        }

        uint64_t read_location(std::span<const uint64_t> register_file,
                               TransitionLocation location,
                               Value *frame_pointer,
                               std::span<uint64_t> scratch)
        {
            switch(location.area())
            {
                case TransitionLocationArea::RegisterFile:
                    {
                        size_t offset = static_cast<size_t>(location.offset());
                        assert(offset < register_file.size());
                        return register_file[offset];
                    }
                case TransitionLocationArea::Stack:
                    return load_stack_word(frame_pointer, location.offset());
                case TransitionLocationArea::Scratch:
                    {
                        size_t offset = static_cast<size_t>(location.offset());
                        assert(offset < scratch.size());
                        return scratch[offset];
                    }
            }
            fatal("invalid transition location area");
        }

        void write_location(TransitionLocation location, uint64_t value,
                            Value *frame_pointer, std::span<uint64_t> scratch)
        {
            switch(location.area())
            {
                case TransitionLocationArea::RegisterFile:
                    fatal("transition program writes its register file");
                case TransitionLocationArea::Stack:
                    store_stack_word(frame_pointer, location.offset(), value);
                    return;
                case TransitionLocationArea::Scratch:
                    {
                        size_t offset = static_cast<size_t>(location.offset());
                        assert(offset < scratch.size());
                        scratch[offset] = value;
                        return;
                    }
            }
            fatal("invalid transition location area");
        }
    }  // namespace

    extern "C" Value
    cl_execute_transition_program(ThreadState *thread,
                                  const TransitionInstruction *program,
                                  Value *frame_pointer)
    {
        assert(thread != nullptr);
        assert(program != nullptr);
        assert(program->kind() == TransitionInstructionKind::BeginTransition);
        assert(frame_pointer != nullptr);

        TransitionExecutionContext &context =
            thread->transition_execution_context();
        std::span<uint64_t> scratch =
            context.ensure_scratch(program->scratch_slot_count());
        std::span<const uint64_t> register_file = context.register_file();
        assert(!scratch.empty());
        for(const TransitionInstruction *instruction = program + 1;;
            ++instruction)
        {
            switch(instruction->kind())
            {
                case TransitionInstructionKind::BeginTransition:
                    fatal("transition executor encountered a second header");
                case TransitionInstructionKind::Transfer:
                    {
                        uint64_t value = read_location(
                            register_file, instruction->transfer_source(),
                            frame_pointer, scratch);
                        write_location(instruction->transfer_destination(),
                                       value, frame_pointer, scratch);
                        break;
                    }
                case TransitionInstructionKind::Uninitialized:
                    scratch[static_cast<size_t>(instruction - program)] =
                        Value::not_present().as.integer;
                    break;
                case TransitionInstructionKind::BoxF64:
                    {
                        uint64_t source = read_location(
                            register_file, instruction->box_f64_source(),
                            frame_pointer, scratch);
                        // Transition execution is a no-safepoint region, so
                        // allocation results may remain as raw scratch words
                        // until they are installed in the interpreter frame.
                        Value boxed =
                            box_float(thread, std::bit_cast<double>(source));
                        size_t result_index =
                            static_cast<size_t>(instruction - program);
                        assert(result_index < scratch.size());
                        scratch[result_index] = boxed.as.integer;
                        break;
                    }
                case TransitionInstructionKind::ResumeInterpreter:
                    {
                        CodeObject *code_object =
                            instruction->interpreter_code_object();
                        // The assignment program has consumed all overlapping
                        // spills.
                        std::fill(
                            code_object->interpreter_frame_low(frame_pointer),
                            frame_pointer - FrameBelowFpSlots -
                                code_object->n_locals -
                                code_object->n_temporaries,
                            Value::not_present());
                        frame_pointer[FrameHeaderSavedOperandOffset] =
                            Value::not_present();
                        frame_pointer[FrameHeaderContinuationOffset] =
                            Value::not_present();
                        frame_pointer[FrameHeaderCodeObjectOffset] =
                            Value::from_oop(code_object);
                        frame_pointer[FrameHeaderSavedPcOffset] =
                            encode_frame_payload_ptr(
                                code_object->interpreted_pc_for_offset(
                                    instruction->resume_pc_offset()));
                        return value_from_word(scratch[0]);
                    }
                default:
                    fatal("unsupported transition instruction");
            }
        }
        fatal("transition executor reached the end without a terminal");
    }

}  // namespace cl::jit
