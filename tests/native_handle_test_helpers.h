#ifndef CL_NATIVE_HANDLE_TEST_HELPERS_H
#define CL_NATIVE_HANDLE_TEST_HELPERS_H

#include "api/extension_handle.h"
#include "bytecode/code_object.h"
#include "memory/scoped_root.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <cassert>

namespace cl::test
{
    // Gives test handles the same described stack frame as an initializer.
    class NativeHandleRootRegion
    {
    public:
        explicit NativeHandleRootRegion(ThreadState *thread);
        ~NativeHandleRootRegion();

        NativeHandleRootRegion(const NativeHandleRootRegion &) = delete;
        NativeHandleRootRegion &
        operator=(const NativeHandleRootRegion &) = delete;

        clover_context make_context() const { return context; }

    private:
        ThreadState *thread;
        Value *fp;
        SafepointScanRecord previous_scan_record;
        // Reentry may replace the current publication. Keep the saved cells
        // independently writable until the destructor restores them.
        ScopedRoot previous_accumulator_root;
        ScopedRoot previous_active_code_object_root;
        clover_context context;
    };

    inline NativeHandleRootRegion::NativeHandleRootRegion(ThreadState *_thread)
        : thread(_thread), fp(nullptr),
          previous_scan_record(thread->safepoint_scan_record()),
          previous_accumulator_root(
              *thread, HeapReferenceSlot(
                           &previous_scan_record.accumulator_or_not_present)),
          previous_active_code_object_root(
              *thread,
              HeapReferenceSlot(
                  &previous_scan_record.active_code_object_or_not_present)),
          context{}
    {
        CodeObject *layout =
            thread->get_machine()->native_module_initializer_layout().value();
        fp = layout->interpreter_frame_pointer(thread->clover_frame_frontier());
        assert(layout->interpreter_frame_low(fp) >=
               thread->clover_stack_begin());
        thread->link_native_entry_frame(fp);
        layout->clear_interpreter_parameter_padding(fp);
        fp[layout->encode_reg(0)] = Value::None();
        context = make_extension_context(thread, fp);
        thread->publish_native_frame({fp, Value::from_oop(layout)});
        thread->publish_safepoint_scan_record(
            SafepointScanRecord::native_frame(fp, *layout));
    }

    inline NativeHandleRootRegion::~NativeHandleRootRegion()
    {
        thread->restore_native_caller(fp);
        thread->publish_safepoint_scan_record(previous_scan_record);
    }
}  // namespace cl::test

#endif  // CL_NATIVE_HANDLE_TEST_HELPERS_H
