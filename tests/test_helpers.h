#ifndef CL_TEST_HELPERS_H
#define CL_TEST_HELPERS_H

#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "bytecode/code_object.h"
#include "compiler/compilation_unit.h"
#include "compiler/parser.h"
#include "compiler/token.h"
#include "compiler/tokenizer.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <gtest/gtest.h>
#include <string>

namespace cl::test
{

    // Available between GoogleTest's global environment setup and teardown.
    ThreadState &compiler_thread();

    enum class ReclamationMode
    {
        Regular,
        EverySafepoint
    };

    inline std::wstring reclamation_source(ReclamationMode mode,
                                           const wchar_t *source)
    {
        const wchar_t *setup = mode == ReclamationMode::Regular
                                   ? L"import gc\nfocused_collection = True\n"
                                   : L"focused_collection = False\n";
        return std::wstring(setup) + source;
    }

    inline TValue<String> native_exception_message(TValue<Exception> exception)
    {
        Tuple *args = exception.extract()->args.extract();
        EXPECT_LE(args->size(), 1u);
        if(args->empty())
        {
            return compiler_thread()
                .get_machine()
                ->get_or_create_interned_string_value(L"");
        }
        Value arg = args->item_unchecked(0);
        EXPECT_TRUE(has_native_layout<String>(arg));
        if(!has_native_layout<String>(arg))
        {
            return compiler_thread()
                .get_machine()
                ->get_or_create_interned_string_value(L"");
        }
        return TValue<String>::from_value_assumed(arg);
    }

    class VmTestContext
    {
    public:
        VirtualMachine &vm() { return vm_; }
        ThreadState *thread() { return vm_.get_default_thread(); }

        ModuleObject *make_test_module_object(TValue<String> name,
                                              Value builtins)
        {
            return thread()->make_module_object(
                name, builtins, Value::None(), Value::None(), Value::None(),
                Value::None(), Value::not_present());
        }

        CodeObject *compile_file(const wchar_t *source)
        {
            return thread()->compile(source, StartRule::File).value();
        }

        bool collect_at_safepoint()
        {
            vm_.request_collection(CollectionKind::Full);
            return !run_file(L"pass\n").is_exception_marker() &&
                   !vm_.safepoint_requests().requested(
                       SafepointAction::ExplicitFullCollection);
        }

        // Source addresses are valid only through the first pre-sweep
        // observation.
        template <typename Observer> bool collect_at_safepoint(Observer observe)
        {
            struct State
            {
                Observer &observe;
                unsigned calls = 0;
            } state{observe};
            vm_.set_safepoint_trace_observer_for_testing(
                [](void *opaque, const gc::CloverHeapAdapter &marks) {
                    auto &state = *static_cast<State *>(opaque);
                    if(++state.calls == 1)
                        state.observe(marks);
                },
                &state);
            bool collected = collect_at_safepoint();
            vm_.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
            return collected && state.calls == 1;
        }

        Value run_file(const wchar_t *source)
        {
            Expected<CodeObject *> code =
                thread()->compile(source, StartRule::File);
            if(code.has_exception())
            {
                return Value::exception_marker();
            }
            return thread()->run_clovervm_code_object(code.value());
        }

    private:
        VirtualMachine vm_;
    };

    class FileRunner
    {
    public:
        explicit FileRunner(const wchar_t *source)
            : return_value(test_context_.run_file(source))
        {
        }

        VmTestContext &test_context() { return test_context_; }
        const VmTestContext &test_context() const { return test_context_; }

    private:
        VmTestContext test_context_;

    public:
        Value return_value;
    };

    inline TValue<Exception>
    expect_compile_python_error(VmTestContext &context, const wchar_t *source,
                                const wchar_t *expected_type_name,
                                const wchar_t *expected_message = nullptr)
    {
        Expected<CodeObject *> code =
            context.thread()->compile(source, StartRule::File);
        EXPECT_TRUE(code.has_exception());
        EXPECT_TRUE(context.thread()->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::Object,
                  context.thread()->pending_exception_kind());
        TValue<Exception> exception =
            context.thread()->pending_exception_object();
        EXPECT_EQ(
            std::wstring(expected_type_name),
            string_as_wchar_t(
                exception.extract()->get_shape()->get_class()->get_name()));
        if(expected_message != nullptr)
        {
            EXPECT_EQ(std::wstring(expected_message),
                      string_as_wchar_t(native_exception_message(exception)));
        }
        return exception;
    }

    struct ParsedFile
    {
        explicit ParsedFile(const wchar_t *source)
            : active_thread(vm.get_default_thread()), compilation_unit(source),
              tokens(
                  tokenize(vm.get_default_thread(), compilation_unit).value()),
              ast(cl::parse(vm.get_default_thread(), tokens, StartRule::File)
                      .value())
        {
        }

        VirtualMachine vm;
        ThreadState::ActivationScope active_thread;
        CompilationUnit compilation_unit;
        TokenVector tokens;
        AstVector ast;
    };

}  // namespace cl::test

#define CL_ASSERT_CONVERT_TO(type, value)                                      \
    ({                                                                         \
        ::cl::Value cl_assert_convert_value = (value);                         \
        ASSERT_TRUE(::cl::has_native_layout<type>(cl_assert_convert_value));   \
        ::cl::native_cast<type>(cl_assert_convert_value);                      \
    })

#endif  // CL_TEST_HELPERS_H
