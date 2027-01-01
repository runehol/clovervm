#ifndef CL_EXTENSION_HANDLE_H
#define CL_EXTENSION_HANDLE_H
#include "bytecode/code_object.h"

#include "gc/write_barrier.h"
#include "memory/root.h"
#include "object_model/value.h"
#include "util/compiler.h"

#include <clovervm/native_module.h>
#include <cstddef>
#include <cstdint>

namespace cl
{
    class ThreadState;
    class HandleChunk;

    namespace native_handle_detail
    {
        inline constexpr size_t frame_handle_cell_count = 8;
    }  // namespace native_handle_detail
}  // namespace cl

struct clover_context
{
    cl::ThreadState *thread;
    cl::Value *next;
    cl::Value *end;
    cl::HandleChunk *current_chunk = nullptr;
};

namespace cl
{
    class HandleChunk final : public HeapObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::HandleChunk;
        static constexpr Mobility mobility = Mobility::Stable;
        static constexpr size_t CellCount = 32;

        HandleChunk() : HeapObject(native_layout)
        {
            for(Value &slot: slots)
            {
                slot = Value::not_present();
            }
        }

        Value slots[CellCount];

        CL_DECLARE_STATIC_VALUE_SPAN(HandleChunk, slots, CellCount);
        CL_DECLARE_STATIC_OBJECT_SIZE(HandleChunk);
    };

    // Native handles point directly into the chunk's slots.
    static_assert(HandleChunk::mobility == Mobility::Stable);

    namespace native_handle_detail
    {
        void advance_handle_chunk_slow(clover_context *ctx);
    }  // namespace native_handle_detail

    ALWAYSINLINE clover_handle handle_from_rooted_slot(clover_context *ctx,
                                                       Value *slot)
    {
        assert(ctx != nullptr);
        assert(slot != nullptr);
        return reinterpret_cast<uintptr_t>(slot);
    }

    ALWAYSINLINE clover_handle allocate_handle(clover_context *ctx, Value value)
    {
        assert(ctx != nullptr);
        assert(ctx->next < ctx->end);
        Value *slot = ctx->next++;
        assert(slot->is_not_present());
        if(HandleChunk *chunk = ctx->current_chunk; unlikely(chunk != nullptr))
        {
            ensure_write_barrier<BarrierStrategy::OwnerFirst>(ctx->thread,
                                                              chunk, value);
        }
        *slot = value;
        if(ctx->next == ctx->end)
        {
            native_handle_detail::advance_handle_chunk_slow(ctx);
        }
        return reinterpret_cast<uintptr_t>(slot);
    }

    ALWAYSINLINE Value resolve_handle(clover_handle handle)
    {
        return *reinterpret_cast<Value *>(handle);
    }

    // A valid handle names a rooted Value cell for this native call. Reload
    // through the view after re-entry and never retain it past the call.
    [[nodiscard]] ALWAYSINLINE Borrowed<> borrow_handle(clover_handle handle)
    {
        return Borrowed<>(reinterpret_cast<Value *>(handle));
    }

    inline clover_context make_extension_context(ThreadState *thread, Value *fp)
    {
        assert(thread != nullptr);
        Value *begin = fp - FrameBelowFpSlots -
                       int32_t(native_handle_detail::frame_handle_cell_count);
        for(size_t idx = 0; idx < native_handle_detail::frame_handle_cell_count;
            ++idx)
        {
            begin[idx] = Value::not_present();
        }
        return clover_context{
            thread, begin,
            begin + native_handle_detail::frame_handle_cell_count - 1};
    }
}  // namespace cl

#endif  // CL_EXTENSION_HANDLE_H
