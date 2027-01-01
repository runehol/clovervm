#include "api/clover_entry.h"

#include "builtin_types/module_object.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "runtime/runtime_helpers.h"
#include "runtime/virtual_machine.h"

namespace cl
{
    Expected<CodeObject *> make_clover_function_entry_adapter_code_object(
        ThreadState *thread, VirtualMachine *vm, uint32_t n_args)
    {
        if(n_args > MaxCloverFunctionEntryAdapterArgs)
        {
            return Expected<CodeObject *>::raise_exception(
                thread, L"SystemError",
                L"unsupported Clover function entry adapter arity");
        }

        TValue<String> adapter_name = vm->get_or_create_interned_string_value(
            L"<clover_function_entry_adapter>");
        Scope *local_scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(),
                               local_scope, adapter_name);
        code.configure_positional_function(n_args + 1);
        {
            CodeObjectBuilder::TemporaryReg callable_reg(code);
            CL_TRY(code.emit_mov(0, callable_reg[0], parameter_register(0)));

            CodeObjectBuilder::TemporaryReg call_args(code, n_args);
            for(uint32_t arg_idx = 0; arg_idx < n_args; ++arg_idx)
            {
                CL_TRY(code.emit_mov(0, call_args[arg_idx],
                                     parameter_register(arg_idx + 1)));
            }

            JumpTarget handler(&code);
            ExceptionTableRangeBuilder range(&code, handler);
            RegisterIndex first_arg =
                n_args == 0 ? callable_reg[0] : call_args[0];
            CL_TRY(code.emit_call_positional(0, callable_reg[0], first_arg,
                                             uint8_t(n_args)));
            range.close();
            CL_TRY(code.emit_return_to_native(0));

            CL_TRY(handler.resolve());
            CL_TRY(code.emit_return_exception_marker_to_native(0));
        }
        // Native entry runs this adapter directly, bypassing managed tier
        // selection. It must never spend a tiering budget in Enter.
        CodeObject *adapter = CL_TRY(code.finalize());
        adapter->jit_tiering_budget = 0;
        return Expected<CodeObject *>::ok(adapter);
    }

}  // namespace cl
