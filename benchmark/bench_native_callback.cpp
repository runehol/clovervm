#include <benchmark/benchmark.h>

#include "builtin_types/unicode.h"
#include "bytecode/code_object.h"
#include "compiler/parser.h"
#include "memory/root.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

namespace
{
    using namespace cl;

    // Keep the same two-argument call site and loop in all three cases.
    // The native targets use the VM's ordinary CallIntrinsic2 adapter.
    constexpr wchar_t source[] = LR"(
def increment(value):
    return value + 1

def python_step(callback, value):
    return value + 1

def run(target, n):
    if target is None:
        target = python_step
    callback = increment
    value = 0
    for i in range(n):
        value = target(callback, value)
    return value

run
)";

    [[nodiscard]] Value native_step(ThreadState *, Value, Value value)
    {
        return Value::from_smi(value.get_smi() + 1);
    }

    [[nodiscard]] Value native_callback(ThreadState *thread, Value callback,
                                        Value value)
    {
        return thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(callback), value);
    }

    void BM_NativeCallback(benchmark::State &state, IntrinsicFunction2 native)
    {
        VirtualMachine vm;
        ThreadState *thread = vm.get_default_thread();
        ThreadState::ActivationScope active(thread);
        auto report_exception = [&] {
            state.SkipWithError(
                unicode::encode_utf8(format_pending_python_exception(thread))
                    .c_str());
        };

        Expected<CodeObject *> compiled =
            thread->compile(source, StartRule::File);
        if(compiled.has_exception())
            return report_exception();
        Value entry = thread->run_clovervm_code_object(compiled.value());
        if(entry.is_exception_marker())
            return report_exception();
        StackRoot<TValue<Function>> run(
            thread, TValue<Function>::from_value_assumed(entry));
        StackRoot<> target(thread, Value::None());
        if(native != nullptr)
        {
            Expected<TValue<Function>> function =
                make_intrinsic_function(&vm, native);
            if(function.has_exception())
                return report_exception();
            target = function.value().raw_value();
        }

        const Value n = Value::from_smi(state.range(0));
        auto run_batch = [&]() {
            Value result =
                thread->call_clovervm_function(run.value(), target.value(), n);
            if(result == n)
                return true;
            if(result.is_exception_marker())
                report_exception();
            else
                state.SkipWithError("incorrect native callback result");
            return false;
        };
        // Warm the call site and check the result once per 100,000 calls.
        if(!run_batch())
            return;
        for(auto _: state)
        {
            if(!run_batch())
                return;
        }
        state.SetItemsProcessed(state.iterations() * state.range(0));
    }

    BENCHMARK_CAPTURE(BM_NativeCallback, PythonToPython, nullptr)->Arg(100000);
    BENCHMARK_CAPTURE(BM_NativeCallback, PythonToCppToPython, native_callback)
        ->Arg(100000);
    BENCHMARK_CAPTURE(BM_NativeCallback, PythonToCpp, native_step)->Arg(100000);
}  // namespace
