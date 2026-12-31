#include <clovervm/clovervm.h>

#include "builtin_types/str.h"
#include "builtin_types/unicode.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_print.h"
#include "cli/repl.h"
#include "compiler/parser.h"
#include "compiler/source_text.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "platform/file_io.h"
#include "runtime/exception_object.h"
#include "runtime/system_exit.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fmt/core.h>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

struct clover_vm
{
    explicit clover_vm(std::span<const std::wstring> argv,
                       clover_system_exit_output output)
        : vm(argv), system_exit_output(output)
    {
    }

    cl::VirtualMachine vm;
    clover_system_exit_output system_exit_output;
};

namespace
{
    std::optional<std::wstring> decode_api_string(const char *str)
    {
        return cl::unicode::decode_utf8_c_string(str);
    }

    void report_pending_python_exception(cl::ThreadState *thread)
    {
        const std::wstring formatted =
            cl::format_pending_python_exception(thread);
        const std::wstring_view text(formatted);
        std::string message;
        size_t start = 0;
        for(size_t index = 0; index < text.size(); ++index)
        {
            uint32_t codepoint = static_cast<uint32_t>(text[index]);
            if(codepoint < 0xd800 || codepoint > 0xdfff)
                continue;

            // Python strings may contain surrogates. Escape them so the
            // host still receives a valid UTF-8 diagnostic.
            message +=
                cl::unicode::encode_utf8(text.substr(start, index - start));
            fmt::format_to(std::back_inserter(message), "\\u{:04x}", codepoint);
            start = index + 1;
        }
        message += cl::unicode::encode_utf8(text.substr(start));
        message += '\n';
        cl::write_process_stderr(
            {reinterpret_cast<const uint8_t *>(message.data()),
             message.size()});
        thread->clear_pending_exception();
    }

    clover_status run_code_object(cl::ThreadState *thread, cl::CodeObject *code,
                                  bool print_bytecode,
                                  clover_system_exit_output output,
                                  int *exit_code)
    {
        if(print_bytecode)
        {
            fmt::print("{}\n", *code);
        }

        cl::Value result = thread->run_clovervm_code_object(code);
        if(result.is_exception_marker())
        {
            if(cl::consume_system_exit(*thread, output, exit_code))
                return CLOVER_STATUS_OK;
            report_pending_python_exception(thread);
            return CLOVER_STATUS_ERROR;
        }
        if(exit_code != nullptr)
            *exit_code = 0;
        return CLOVER_STATUS_OK;
    }

    clover_status run_file_impl(clover_vm *api_vm, const char *path,
                                bool print_bytecode, int *exit_code)
    {
        if(api_vm == nullptr)
        {
            std::cerr << "clover_vm_run_file called with null vm\n";
            return CLOVER_STATUS_ERROR;
        }

        std::optional<std::wstring> filename = decode_api_string(path);
        if(!filename.has_value())
        {
            std::cerr << "failed to decode source filename\n";
            return CLOVER_STATUS_ERROR;
        }
        std::optional<std::wstring> file_contents =
            cl::read_source_text_file(*filename);
        if(!file_contents.has_value())
        {
            std::cerr << "failed to open or decode source file '" << path
                      << "'\n";
            return CLOVER_STATUS_ERROR;
        }

        cl::ThreadState *thread = api_vm->vm.get_default_thread();
        cl::ThreadState::ActivationScope activation(thread);
        cl::Expected<cl::CodeObject *> code = thread->compile(
            file_contents->c_str(), cl::StartRule::File, filename->c_str());
        if(code.has_exception())
        {
            report_pending_python_exception(thread);
            return CLOVER_STATUS_ERROR;
        }
        return run_code_object(thread, code.value(), print_bytecode,
                               api_vm->system_exit_output, exit_code);
    }

    clover_status run_string_impl(clover_vm *api_vm, const char *source,
                                  bool print_bytecode, int *exit_code)
    {
        if(api_vm == nullptr)
        {
            std::cerr << "clover_vm_run_string called with null vm\n";
            return CLOVER_STATUS_ERROR;
        }

        std::optional<std::wstring> source_text = decode_api_string(source);
        if(!source_text.has_value())
        {
            std::cerr << "failed to decode source string\n";
            return CLOVER_STATUS_ERROR;
        }
        cl::ThreadState *thread = api_vm->vm.get_default_thread();
        cl::ThreadState::ActivationScope activation(thread);
        cl::Expected<cl::CodeObject *> code =
            thread->compile(source_text->c_str(), cl::StartRule::File);
        if(code.has_exception())
        {
            report_pending_python_exception(thread);
            return CLOVER_STATUS_ERROR;
        }
        return run_code_object(thread, code.value(), print_bytecode,
                               api_vm->system_exit_output, exit_code);
    }
}  // namespace

extern "C"
{

    CL_EXPORT void clover_vm_config_init(clover_vm_config *config)
    {
        if(config != nullptr)
            *config = {CLOVER_SIGNALS_LEAVE_UNCHANGED, 0, nullptr,
                       CLOVER_SYSTEM_EXIT_SILENT};
    }

    CL_EXPORT clover_vm *clover_vm_new(const clover_vm_config *config)
    {
        if(config == nullptr)
        {
            std::cerr << "clover_vm_new called with null config\n";
            return nullptr;
        }
        if(config->argc != 0 && config->argv == nullptr)
        {
            std::cerr << "clover_vm_new called with null argv\n";
            return nullptr;
        }
        std::underlying_type_t<clover_system_exit_output> output;
        std::memcpy(&output, &config->system_exit_output, sizeof(output));
        if(output != CLOVER_SYSTEM_EXIT_SILENT &&
           output != CLOVER_SYSTEM_EXIT_REPORT)
        {
            std::cerr << "invalid clover SystemExit output policy\n";
            return nullptr;
        }
        std::vector<std::wstring> argv;
        argv.reserve(config->argc);
        for(size_t index = 0; index < config->argc; ++index)
        {
            auto argument = decode_api_string(config->argv[index]);
            if(!argument.has_value())
            {
                std::cerr << "invalid UTF-8 or null argv entry at index "
                          << index << "\n";
                return nullptr;
            }
            argv.push_back(std::move(*argument));
        }
        // Reject malformed C input without loading an out-of-range C++ enum.
        std::underlying_type_t<clover_signal_policy> policy;
        std::memcpy(&policy, &config->signal_policy, sizeof(policy));
        switch(policy)
        {
            case CLOVER_SIGNALS_LEAVE_UNCHANGED:
                break;
            case CLOVER_SIGNALS_INSTALL:
#ifdef SIGPIPE
                if(std::signal(SIGPIPE, SIG_IGN) == SIG_ERR)
                {
                    std::cerr << "failed to install SIGPIPE policy\n";
                    return nullptr;
                }
#endif
                break;
            default:
                std::cerr << "invalid clover signal policy\n";
                return nullptr;
        }
        // The config is not retained. Signal disposition is process-wide and
        // is intentionally not restored by clover_vm_destroy.
        return new clover_vm(argv, config->system_exit_output);
    }

    CL_EXPORT void clover_vm_destroy(clover_vm *vm)
    {
        if(vm != nullptr)
            vm->vm.flush_standard_streams_for_shutdown();
        delete vm;
    }

    CL_EXPORT void clover_vm_set_trace_instructions(clover_vm *vm, int enabled)
    {
        if(vm == nullptr)
        {
            return;
        }
        vm->vm.get_default_thread()->set_trace_interpreter_instructions(
            enabled != 0);
    }

    CL_EXPORT clover_status clover_vm_run_file(clover_vm *vm, const char *path,
                                               int print_bytecode,
                                               int *exit_code)
    {
        const clover_status status =
            run_file_impl(vm, path, print_bytecode != 0, exit_code);
        if(status == CLOVER_STATUS_ERROR && exit_code != nullptr)
            *exit_code = 1;
        return status;
    }

    CL_EXPORT clover_status clover_vm_run_string(clover_vm *vm,
                                                 const char *source,
                                                 int print_bytecode,
                                                 int *exit_code)
    {
        const clover_status status =
            run_string_impl(vm, source, print_bytecode != 0, exit_code);
        if(status == CLOVER_STATUS_ERROR && exit_code != nullptr)
            *exit_code = 1;
        return status;
    }

    CL_EXPORT clover_status clover_vm_run_interactive(clover_vm *vm,
                                                      int print_bytecode)
    {
        if(vm == nullptr)
        {
            std::cerr << "clover_vm_run_interactive called with null vm\n";
            return CLOVER_STATUS_ERROR;
        }

        return cl::run_repl(vm->vm, print_bytecode != 0) == 0
                   ? CLOVER_STATUS_OK
                   : CLOVER_STATUS_ERROR;
    }

}  // extern "C"
