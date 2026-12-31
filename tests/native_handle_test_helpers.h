#ifndef CL_NATIVE_HANDLE_TEST_HELPERS_H
#define CL_NATIVE_HANDLE_TEST_HELPERS_H

#include "api/extension_handle.h"
#include "bytecode/code_object.h"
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
        clover_context context;
    };

    inline NativeHandleRootRegion::NativeHandleRootRegion(ThreadState *_thread)
        : thread(_thread), fp(nullptr), context{}
    {
        CodeObject *layout =
            thread->get_machine()->native_module_initializer_layout().value();
        fp = layout->interpreter_frame_pointer(thread->clover_frame_frontier());
        assert(layout->interpreter_frame_low(fp) >=
               thread->clover_stack_begin());
        thread->link_native_entry_frame(fp);
        layout->clear_interpreter_parameter_padding(fp);
        fp[layout->frame_offset_for_register(0)] = Value::None();
        context = make_extension_context(thread, fp);
        thread->publish_native_frame(fp, Value::from_oop(layout));
    }

    inline NativeHandleRootRegion::~NativeHandleRootRegion()
    {
        thread->restore_native_caller(fp);
    }
}  // namespace cl::test

#endif  // CL_NATIVE_HANDLE_TEST_HELPERS_H
