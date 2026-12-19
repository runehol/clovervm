#include "runtime/gc_module.h"

#include "builtin_types/int.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "memory/safepoint_requests.h"
#include "object_model/native_function.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

namespace cl
{
    [[nodiscard]] static Value gc_collect(ThreadState *thread, Value generation)
    {
        if(!is_intlike_value(generation))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"generation must be an integer");
        }

        // Every nonnegative bound includes the only collection we run.
        // The intrinsic's ReturnOrRaiseException polls before resuming Python.
        SmiViewStorage storage;
        if(intlike_value_bigint_view(generation, &storage).signum >= 0)
        {
            thread->get_machine()->safepoint_requests().request(
                SafepointAction::Collection);
        }
        // Evacuation retires whole source heaps without counting dead objects.
        return Value::from_smi(0);
    }

    Value install_gc_functions(ThreadState *thread, ModuleObject *module)
    {
        auto *vm = thread->get_machine();
        StackRoot<TValue<Tuple>> defaults(thread,
                                          thread->make_object_value<Tuple>(1));
        defaults.extract()->initialize_item_unchecked(thread, 0,
                                                      Value::from_smi(2));
        static constexpr const wchar_t *names[] = {L"generation"};
        const auto collect = with_keyword_parameter_names(
            with_defaults(builtin_intrinsic_method(
                              L"collect", gc_collect,
                              L"Run a full collection for nonnegative "
                              L"generations. Always return zero."),
                          defaults.value()),
            names, 1, 0);
        StackRoot<TValue<Function>> function(
            thread, CL_TRY(make_intrinsic_function(
                        vm, collect,
                        NativeFunctionMetadata::for_builtin_module(*module))));
        CL_TRY(module->set_own_property(
            thread, vm->get_or_create_interned_string_value(collect.name),
            function.raw_value()));
        return Value::None();
    }
}  // namespace cl
