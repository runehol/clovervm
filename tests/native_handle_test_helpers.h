#ifndef CL_NATIVE_HANDLE_TEST_HELPERS_H
#define CL_NATIVE_HANDLE_TEST_HELPERS_H

#include "api/extension_handle.h"
#include "runtime/thread_state.h"
#include <array>
#include <optional>

namespace cl::test
{
    // Model the initial handle cells of an extension call without entering
    // Python.
    class NativeHandleRootRegion
    {
    public:
        explicit NativeHandleRootRegion(ThreadState *thread) : thread_(thread)
        {
            for(size_t i = 0; i < cells_.size(); ++i)
            {
                cells_[i] = Value::not_present();
                roots_[i].emplace(thread, &cells_[i]);
            }
        }
        NativeHandleRootRegion(const NativeHandleRootRegion &) = delete;
        NativeHandleRootRegion &
        operator=(const NativeHandleRootRegion &) = delete;

        clover_context make_context()
        {
            return {thread_, cells_.data(), &cells_.back()};
        }

    private:
        ThreadState *thread_;
        std::array<Value, native_handle_detail::frame_handle_cell_count> cells_;
        std::array<std::optional<RegisteredBorrowedRoot<>>,
                   native_handle_detail::frame_handle_cell_count>
            roots_;
    };
}  // namespace cl::test

#endif  // CL_NATIVE_HANDLE_TEST_HELPERS_H
