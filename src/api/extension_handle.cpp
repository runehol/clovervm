#include "api/extension_handle.h"

#include "runtime/thread_state.h"

namespace cl
{
    namespace native_handle_detail
    {
        void advance_handle_chunk_slow(clover_context *ctx)
        {
            assert(ctx != nullptr);
            assert(ctx->thread != nullptr);
            assert(ctx->handle_chunk_next == ctx->handle_chunk_end);

            HandleChunk *chunk = ctx->thread->make_internal_raw<HandleChunk>();
            Value chunk_value;
            chunk_value.as.ptr = chunk;
            // TODO(write-barrier): Remember the previous HandleChunk if
            // this link crosses generations. The first link is a frame root.
            *ctx->handle_chunk_end = chunk_value;

            ctx->handle_chunk_next = &chunk->slots[0];
            ctx->handle_chunk_end = &chunk->slots[HandleChunk::CellCount - 1];
        }
    }  // namespace native_handle_detail
}  // namespace cl
