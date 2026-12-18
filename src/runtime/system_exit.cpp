#include "runtime/system_exit.h"

#include "builtin_types/bytes.h"
#include "builtin_types/int.h"
#include "builtin_types/module_object.h"
#include "builtin_types/text_codec.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/value_string.h"
#include "platform/file_io.h"
#include "runtime/exception_object.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <cstdio>
#include <span>

namespace cl
{
    namespace
    {
        [[nodiscard]] Value stderr_writer(ThreadState &thread, Value stream)
        {
            auto read = resolve_attr_value_read_descriptor(
                &thread, stream, interned_string(&thread, L"write"));
            return execute_attribute_read(thread, stream, read);
        }

        void write_process_stderr(std::span<const uint8_t> bytes)
        {
            int fd = fileno(stderr);
            if(fd < 0)
                return;

            // The host may have buffered wide-character output on stderr.
            // Flush it before bypassing the FILE's orientation.
            std::fflush(stderr);
            while(!bytes.empty())
            {
                auto result =
                    platform_file_write(fd, bytes.data(), bytes.size());
                if(result.value <= 0)
                    break;
                bytes = bytes.subspan(static_cast<size_t>(result.value));
            }
        }

        void write_process_stderr(ThreadState &thread, TValue<String> text)
        {
            Value bytes = encode_string(&thread, text, CL_CODEC_UTF8);
            if(bytes.is_exception_marker())
                return;

            write_process_stderr(
                bytes_view(TValue<Bytes>::from_value_assumed(bytes)));
        }

        void report_system_exit(ThreadState &thread, Value payload)
        {
            StackRoot<Value> retained_payload(&thread, payload);
            auto *vm = thread.get_machine();
            auto name = interned_string(&thread, L"stderr");
            StackRoot<Value> stream(
                &thread, vm->sys_module().extract()->get_own_property(name));
            bool use_process_stderr = stream.raw_value().is_none() ||
                                      stream.raw_value().is_not_present();
            StackRoot<Value> writer(
                &thread, use_process_stderr
                             ? Value::not_present()
                             : stderr_writer(thread, stream.raw_value()));
            if(use_process_stderr ||
               (!writer.raw_value().is_not_present() &&
                !writer.raw_value().is_exception_marker()))
            {
                Value text =
                    value_to_str_string(&thread, retained_payload.raw_value());
                if(!text.is_exception_marker())
                {
                    if(use_process_stderr)
                        write_process_stderr(
                            thread, TValue<String>::from_value_assumed(text));
                    else
                        (void)thread.call_value_positional(writer.raw_value(),
                                                           &text, 1);
                }
            }
            thread.clear_pending_exception();

            // String conversion and writes can replace sys.stderr. Resolve
            // the current stream again for the separately written newline.
            stream = vm->sys_module().extract()->get_own_property(name);
            if(!stream.raw_value().is_none() &&
               !stream.raw_value().is_not_present())
            {
                writer = stderr_writer(thread, stream.raw_value());
                if(!writer.raw_value().is_not_present() &&
                   !writer.raw_value().is_exception_marker())
                {
                    Value newline = interned_string(&thread, L"\n").raw_value();
                    Value result = thread.call_value_positional(
                        writer.raw_value(), &newline, 1);
                    if(!result.is_exception_marker())
                        return;
                }
                thread.clear_pending_exception();
            }
            const uint8_t newline = '\n';
            write_process_stderr({&newline, 1});
        }
    }  // namespace

    bool consume_system_exit(ThreadState &thread,
                             clover_system_exit_output output, int *exit_code)
    {
        if(thread.pending_exception_kind() != PendingExceptionKind::Object)
            return false;

        ThreadState::ActivationScope activation(&thread);
        TValue<Exception> pending = thread.pending_exception_object();
        ClassObject *system_exit = thread.get_machine()->builtin_class_by_name(
            interned_string(&thread, L"SystemExit"));
        if(!is_subclass_of(thread.class_of_value(pending.raw_value()),
                           system_exit))
            return false;

        StackRoot<TValue<Exception>> exception(&thread, pending);
        thread.clear_pending_exception();
        const bool report = output == CLOVER_SYSTEM_EXIT_REPORT;
        if(exit_code == nullptr && !report)
            return true;
        if(report)
            std::fflush(stdout);

        auto read = resolve_attr_value_read_descriptor(
            &thread, exception.raw_value(), interned_string(&thread, L"code"));
        Value code =
            execute_attribute_read(thread, exception.raw_value(), read);
        int status = 1;
        if(code.is_none())
            status = 0;
        else if(is_intlike_value(code))
        {
            SmiViewStorage storage;
            auto integer = bigint_to_int64(
                &thread, intlike_value_bigint_view(code, &storage));
            status = integer.has_exception()
                         ? -1
                         : static_cast<int>(integer.value());
        }
        else if(report)
        {
            thread.clear_pending_exception();
            Value payload = code.is_not_present() || code.is_exception_marker()
                                ? exception.raw_value()
                                : code;
            report_system_exit(thread, payload);
        }
        thread.clear_pending_exception();
        if(exit_code != nullptr)
            *exit_code = status;
        return true;
    }
}  // namespace cl
