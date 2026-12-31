#if defined(__aarch64__)

#include <benchmark/benchmark.h>

#include "builtin_types/tuple.h"
#include "builtin_types/unicode.h"
#include "bytecode/code_object.h"
#include "compiler/parser.h"
#include "jit/jit_code_object.h"
#include "jit/jit_compiler.h"
#include "memory/root.h"
#include "object_model/function.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace
{
    using namespace cl;

    enum class Tier
    {
        Interpreted,
        Compiled
    };

    // Emit ordinary fixed-arity calls. Returning the last argument exercises
    // the highest incoming register without a guard or arithmetic in the leaf.
    std::wstring round_trip_source(int64_t arity)
    {
        std::wstring parameters;
        std::wstring arguments;
        std::wstring result = L"42";
        for(int64_t i = 0; i < arity; ++i)
        {
            if(i != 0)
            {
                parameters += L", ";
                arguments += L", ";
            }
            result = L"p" + std::to_wstring(i);
            parameters += result;
            arguments += i + 1 == arity ? L"42" : std::to_wstring(i);
        }
        return L"def target(" + parameters + L"):\n    return " + result +
               L"\ndef run(target, n):\n"
               L"    total = 0\n"
               L"    for i in range(n):\n"
               L"        total += target(" +
               arguments +
               L")\n"
               L"    return total\n"
               L"(run, target)\n";
    }

    void BM_JitRoundTrip(benchmark::State &state, Tier tier)
    {
        VirtualMachine vm;
        ThreadState *thread = vm.get_default_thread();
        ThreadState::ActivationScope active(thread);
        auto report_exception = [&] {
            state.SkipWithError(
                unicode::encode_utf8(format_pending_python_exception(thread))
                    .c_str());
        };

        const std::wstring source = round_trip_source(state.range(0));
        Expected<CodeObject *> compiled =
            thread->compile(source.c_str(), StartRule::File);
        if(compiled.has_exception())
            return report_exception();
        Value pair = thread->run_clovervm_code_object(compiled.value());
        if(pair.is_exception_marker())
            return report_exception();
        Tuple *functions = native_cast<Tuple>(pair);
        StackRoot<TValue<Function>> run(
            thread,
            TValue<Function>::from_value_assumed(functions->item_unchecked(0)));
        StackRoot<TValue<Function>> target(
            thread,
            TValue<Function>::from_value_assumed(functions->item_unchecked(1)));

        // Disable automatic compilation even in a tiering-enabled build.
        run.value().extract()->code_object.extract()->jit_tiering_budget = 0;
        CodeObject *code = target.value().extract()->code_object.extract();
        code->jit_tiering_budget = 0;
        if(tier == Tier::Compiled)
        {
            auto jit_code = jit::compile_jit_code(*thread, *code);
            if(!jit_code)
                return state.SkipWithError(
                    "could not compile round-trip target");
            code->publish_jit_code(jit_code.value());
            state.counters["code_bytes"] =
                static_cast<double>(jit_code.value()->encoded_code_size());
            state.counters["frame_slots"] =
                jit_code.value()->frame_layout().frame_size_in_slots();
        }

        auto run_batch = [&](int64_t n) {
            Value result = thread->call_clovervm_function(
                run.value(), target.value().raw_value(), Value::from_smi(n));
            if(result == Value::from_smi(42 * n))
                return true;
            if(result.is_exception_marker())
                report_exception();
            else
                state.SkipWithError("incorrect JIT round-trip result");
            return false;
        };

        // Trace only a short untimed batch. An interpreted call enters target,
        // while a normal compiled return resumes directly in run.
        const char *trace = std::getenv("CLOVERVM_BENCHMARK_JIT_TRACE");
        if(trace != nullptr && std::string_view(trace) == "1")
        {
            thread->set_trace_interpreter_instructions(true);
            bool ok = run_batch(2);
            thread->set_trace_interpreter_instructions(false);
            if(!ok)
                return;
        }

        constexpr int64_t calls = 100000;
        if(!run_batch(calls))
            return;
        for(auto _: state)
        {
            if(!run_batch(calls))
                return;
        }
        if(run.value().extract()->code_object.extract()->has_jit_code() ||
           target.value().extract()->code_object.extract()->has_jit_code() !=
               (tier == Tier::Compiled))
            return state.SkipWithError("unexpected tier in JIT round trip");
        state.SetItemsProcessed(state.iterations() * calls);
    }

    BENCHMARK_CAPTURE(BM_JitRoundTrip, Interpreted, Tier::Interpreted)
        ->Arg(0)
        ->Arg(1)
        ->Arg(2)
        ->Arg(4)
        ->Arg(8);
    BENCHMARK_CAPTURE(BM_JitRoundTrip, Compiled, Tier::Compiled)
        ->Arg(0)
        ->Arg(1)
        ->Arg(2)
        ->Arg(4)
        ->Arg(8);
}  // namespace

#endif
