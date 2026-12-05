#ifndef CL_NATIVE_HANDLE_TEST_HELPERS_H
#define CL_NATIVE_HANDLE_TEST_HELPERS_H

#include "api/extension_handle.h"
#include "memory/scoped_root.h"
#include "runtime/thread_state.h"
#include <cassert>

namespace cl::test
{
    // Reserves bare Clover stack slots for tests of the current frontier
    // protocol.
    class NativeHandleRootRegion
    {
    public:
        explicit NativeHandleRootRegion(ThreadState *thread);
        ~NativeHandleRootRegion();

        NativeHandleRootRegion(const NativeHandleRootRegion &) = delete;
        NativeHandleRootRegion &
        operator=(const NativeHandleRootRegion &) = delete;

        clover_context make_context() const
        {
            return clover_context{thread, begin, end, false};
        }

    private:
        ThreadState *thread;
        Value *previous_frontier;
        SafepointScanRecord previous_scan_record;
        // Reentry may replace the current publication. Keep the saved cells
        // independently writable until the destructor restores them.
        ScopedRoot previous_accumulator_root;
        ScopedRoot previous_active_code_object_root;
        Value *begin;
        Value *end;
    };

    inline NativeHandleRootRegion::NativeHandleRootRegion(ThreadState *_thread)
        : thread(_thread), previous_frontier(thread->clover_frame_frontier()),
          previous_scan_record(thread->safepoint_scan_record()),
          previous_accumulator_root(
              *thread, HeapReferenceSlot(
                           &previous_scan_record.accumulator_or_not_present)),
          previous_active_code_object_root(
              *thread,
              HeapReferenceSlot(
                  &previous_scan_record.active_code_object_or_not_present)),
          begin(nullptr), end(nullptr)
    {
        assert(thread != nullptr);
        begin = previous_frontier -
                int32_t(native_handle_detail::frame_handle_cell_count);
        end = previous_frontier - 1;
        assert(begin >= thread->clover_stack_begin());
        for(Value *slot = begin; slot <= end; ++slot)
        {
            *slot = Value::not_present();
        }
        thread->set_clover_frame_frontier(begin);
        SafepointScanRecord record = previous_scan_record;
        record.lowest_live_stack_slot = begin;
        thread->publish_safepoint_scan_record(record);
    }

    inline NativeHandleRootRegion::~NativeHandleRootRegion()
    {
        thread->set_clover_frame_frontier(previous_frontier);
        thread->publish_safepoint_scan_record(previous_scan_record);
    }
}  // namespace cl::test

#endif  // CL_NATIVE_HANDLE_TEST_HELPERS_H
