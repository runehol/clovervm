#include "import_system/native_extension_loader.h"

#include <clovervm/native_module.h>

#include "api/extension_handle.h"
#include "api/native_module_api_internal.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "bytecode/code_object.h"
#include "import_system/module_finder.h"
#include "import_system/native_extension_loader_internal.h"
#include "memory/scoped_root.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <string>

namespace cl
{
    namespace
    {
        Value set_native_import_error(ThreadState *thread,
                                      const std::wstring &message)
        {
            return thread->set_pending_builtin_exception_string(
                L"ImportError", string_value(thread, message));
        }

        Value native_init_symbol_name(ThreadState *thread,
                                      const ModuleSpec &spec,
                                      std::string &symbol_name)
        {
            symbol_name = "clover_module_init_";
            for(wchar_t ch: spec.name)
            {
                if(ch == L'.')
                {
                    symbol_name += '_';
                    continue;
                }
                if(ch < 0 || ch > 0x7f)
                {
                    std::wstring message =
                        L"native module name must be ASCII: '";
                    message += spec.name;
                    message += L"'";
                    return set_native_import_error(thread, message);
                }
                symbol_name += static_cast<char>(ch);
            }
            return Value::None();
        }

        void append_ascii(std::wstring &target, const char *text)
        {
            while(*text != '\0')
            {
                target += static_cast<unsigned char>(*text);
                ++text;
            }
        }

        Value native_library_error(ThreadState *thread,
                                   const std::wstring &prefix,
                                   const std::wstring &module_name)
        {
            std::wstring message = prefix;
            message += L"'";
            message += module_name;
            message += L"': ";
            const char *detail = native_library_last_error();
            if(detail == nullptr)
            {
                message += L"unknown dynamic loader error";
            }
            else
            {
                append_ascii(message, detail);
            }
            return set_native_import_error(thread, message);
        }

        NativeLibraryHandle *get_or_open_native_library(ThreadState *thread,
                                                        const ModuleSpec &spec)
        {
            NativeLibraryHandleCache &cache =
                thread->get_machine()->native_library_handle_cache();
            std::lock_guard<std::mutex> lock(cache.mutex);

            auto found = cache.handles.find(spec.origin);
            if(found != cache.handles.end())
            {
                return found->second.get();
            }

            std::unique_ptr<NativeLibraryHandle> handle =
                std::make_unique<NativeLibraryHandle>();
            handle->platform_handle = native_library_open(spec.origin);
            if(handle->platform_handle == nullptr)
            {
                native_library_error(thread, L"cannot open native module ",
                                     spec.name);
                return nullptr;
            }

            NativeLibraryHandle *result = handle.get();
            cache.handles.emplace(spec.origin, std::move(handle));
            return result;
        }

        Value set_native_init_failed_without_exception(ThreadState *thread,
                                                       const ModuleSpec &spec)
        {
            std::wstring message = L"native module init failed without "
                                   L"setting an exception for '";
            message += spec.name;
            message += L"'";
            return set_native_import_error(thread, message);
        }

        Value set_native_init_succeeded_with_exception(ThreadState *thread,
                                                       const ModuleSpec &spec)
        {
            std::wstring message = L"native module init returned success with "
                                   L"an exception set for '";
            message += spec.name;
            message += L"'";
            return thread->set_pending_builtin_exception_string(
                L"SystemError", string_value(thread, message));
        }
    }  // namespace

    Value exec_native_extension_module(ThreadState *thread,
                                       const ModuleSpec &spec,
                                       ModuleObject *module)
    {
        std::string symbol_name;
        Value symbol_result =
            native_init_symbol_name(thread, spec, symbol_name);
        if(symbol_result.is_exception_marker())
        {
            return symbol_result;
        }

        NativeLibraryHandle *library = get_or_open_native_library(thread, spec);
        if(library == nullptr)
        {
            return Value::exception_marker();
        }

        void *init_symbol = native_library_symbol(library->platform_handle,
                                                  symbol_name.c_str());
        if(init_symbol == nullptr)
        {
            std::wstring message = L"native module '";
            message += spec.name;
            message += L"' does not export '";
            for(char ch: symbol_name)
            {
                message += static_cast<unsigned char>(ch);
            }
            message += L"'";
            return set_native_import_error(thread, message);
        }

        auto init_function = reinterpret_cast<clover_status (*)(
            clover_context *, clover_native_module_builder *)>(init_symbol);
        clover_native_module_builder builder{thread, module};
        clover_status status;
        if constexpr(native_handle_detail::cl_indirect_handles)
        {
            CodeObject *layout = CL_TRY(
                thread->get_machine()->native_module_initializer_layout());
            Value *previous_frontier = thread->clover_frame_frontier();
            Value *fp = layout->interpreter_frame_pointer(previous_frontier);
            Value *low = fp - layout->get_interpreter_below_fp_slots();
            assert(low >= thread->clover_stack_begin());
            assert(layout->get_interpreter_below_fp_slots() ==
                   native_handle_detail::frame_handle_cell_count);
            // Keep the current frontier-based link until re-entry changes.
            fp[FrameHeaderPreviousFpOffset] =
                encode_frame_payload_ptr(previous_frontier);
            fp[FrameHeaderCompiledReturnPcOffset] = Value::not_present();
            fp[FrameHeaderReturnCodeObjectOffset] = Value::not_present();
            fp[FrameHeaderReturnPcOffset] = Value::not_present();
            layout->clear_interpreter_parameter_padding(fp);
            fp[layout->encode_reg(0)] = Value::from_oop(module);
            clover_context ctx = make_extension_context(thread, fp);

            SafepointScanRecord previous_scan = thread->safepoint_scan_record();
            ScopedRoot previous_accumulator(
                *thread,
                HeapReferenceSlot(&previous_scan.accumulator_or_not_present));
            ScopedRoot previous_active_code(
                *thread, HeapReferenceSlot(
                             &previous_scan.active_code_object_or_not_present));
            SafepointScanRecord initializer_scan = previous_scan;
            initializer_scan.lowest_live_stack_slot = low;
            thread->set_clover_frame_frontier(low);
            thread->publish_safepoint_scan_record(initializer_scan);

            status = init_function(&ctx, &builder);

            thread->set_clover_frame_frontier(previous_frontier);
            thread->publish_safepoint_scan_record(previous_scan);
        }
        else
        {
            clover_context ctx{thread, nullptr, nullptr, false};
            status = init_function(&ctx, &builder);
        }
        if(status == CLOVER_STATUS_OK)
        {
            if(thread->has_pending_exception())
            {
                return set_native_init_succeeded_with_exception(thread, spec);
            }
            return Value::None();
        }
        if(thread->pending_exception_kind() == PendingExceptionKind::None)
        {
            return set_native_init_failed_without_exception(thread, spec);
        }
        return Value::exception_marker();
    }

}  // namespace cl
