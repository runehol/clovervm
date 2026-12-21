#include "jit/jit_compiler.h"

#include "bytecode/code_object.h"
#include "jit/aarch64_backend.h"
#include "jit/aarch64_jit_entry.h"
#include "jit/compilation_session.h"
#include "jit/core_bytecode_translator.h"
#include "jit/core_ir_optimization.h"
#include "jit/graph_builder.h"
#include "jit/jit_code_object.h"
#include "runtime/thread_state.h"

#include <utility>

namespace cl::jit
{
    Result<JitCodeObject *, JitCompilationError>
    compile_jit_code(ThreadState &thread, const CodeObject &code_object,
                     const JitCompilerOptions &options)
    {
        if(code_object.function_signature.n_parameters >
           MaxRegisterEntryParameters)
        {
            return Result<JitCodeObject *, JitCompilationError>::error(
                RegisterAllocationError::UnsupportedEntryArity);
        }
        if(options.observer != nullptr)
        {
            options.observer->on_bytecode(code_object);
        }

        CompilationSession session(thread);
        GraphBuilder builder(session, IRLevel::Core);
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
        AArch64CompiledCode compiled = std::move(code_result).value();
        if(options.observer != nullptr)
        {
            options.observer->on_machine_code(compiled.code);
        }

        JitCodeObject *result = thread.make_internal_raw<JitCodeObject>(
            compiled.code.code(),
            select_aarch64_interpreter_tail_jit_entry_thunk(
                code_object.function_signature.n_parameters),
            compiled.code.constant_pool(), compiled.code.tagged_value_count(),
            compiled.code.encoded_code_size(),
            compiled.managed_frame_spill_extent);
        return Result<JitCodeObject *, JitCompilationError>::ok(result);
    }

}  // namespace cl::jit
