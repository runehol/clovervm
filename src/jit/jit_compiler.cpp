#include "jit/jit_compiler.h"

#include "bytecode/code_object.h"
#include "jit/aarch64_backend.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/core_bytecode_translator.h"
#include "jit/core_ir_optimization.h"
#include "jit/graph_builder.h"
#include "jit/instruction.h"
#include "jit/jit_code_object.h"
#include "runtime/thread_state.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl::jit
{
    Result<JitCodeObject *, JitCompilationError>
    compile_jit_code(ThreadState &thread, const CodeObject &code_object,
                     const JitCompilerOptions &options)
    {
        // Native adapters have no Enter instruction or bytecode blocks.
        if(code_object.code.empty())
            return Result<JitCodeObject *, JitCompilationError>::error(
                JitCodeError::NoBytecode);

        // Reserve room for all snapshot values, including the continuation
        // pair, alongside the two fixed inputs of a binary side exit.
        constexpr size_t max_state =
            Instruction::OperandCountMask -
            AddSMIWithSideExitInstruction::side_exit_arguments_operand_index;
        if(BytecodeStateOrder(code_object).snapshot_size() > max_state)
        {
            return Result<JitCodeObject *, JitCompilationError>::error(
                RegisterAllocationError::UnsupportedRecoveryFrame);
        }
        // Incoming stack sources are addressed from the recovered FP,
        // across the argument vector and both machine records.
        const uint32_t arity = code_object.function_signature.n_parameters;
        const uint32_t last_source = aarch64_recovery_delta_slots(arity) +
                                     FrameAboveFpSlots +
                                     aarch64_stack_parameter_count(arity) - 1;
        if(!std::in_range<int16_t>(last_source))
        {
            return Result<JitCodeObject *, JitCompilationError>::error(
                RegisterAllocationError::UnsupportedRecoveryFrame);
        }
        if(options.observer != nullptr)
        {
            options.observer->on_bytecode(code_object);
        }

        CompilationSession session(thread);
        auto builder = GraphBuilder::core(session);
        CoreBytecodeTranslator translator(*thread.get_machine(), code_object,
                                          builder);
        ControlFlowGraph *graph = translator.translate();
        if(options.observer != nullptr)
        {
            options.observer->on_core_ir_translated(*graph);
        }

        auto optimization = optimize_core_ir(session, *graph);
        if(!optimization)
        {
            return Result<JitCodeObject *, JitCompilationError>::error(
                std::move(optimization).error());
        }
        if(options.observer != nullptr)
        {
            options.observer->on_core_ir_optimized(*graph);
        }

        auto code_result =
            compile_to_aarch64(session, *graph, thread.code_cache(),
                               aarch64_jit_side_exit_target(), options);
        if(!code_result)
        {
            return Result<JitCodeObject *, JitCompilationError>::error(
                std::move(code_result).error());
        }
        PublishedCode compiled = std::move(code_result).value();
        if(options.observer != nullptr)
        {
            options.observer->on_machine_code(compiled);
        }

        JitCodeObject *result = thread.make_internal_raw<JitCodeObject>(
            thread.get_machine(), &code_object, compiled.code(),
            select_aarch64_interpreter_tail_jit_entry_thunk(
                code_object.function_signature.n_parameters),
            compiled.constant_pool(), compiled.tagged_value_count(),
            compiled.encoded_code_size(), compiled.frame_layout(),
            compiled.take_reference_maps());
        return Result<JitCodeObject *, JitCompilationError>::ok(result);
    }

}  // namespace cl::jit
