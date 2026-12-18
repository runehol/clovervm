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
            assert(ctx->next == ctx->end);
            assert(ctx->end->is_not_present());

            HandleChunk *chunk = ctx->thread->make_internal_raw<HandleChunk>();
            Value chunk_value;
            chunk_value.as.ptr = chunk;
            // The frame head is a root, and a new stable chunk is already old.
            *ctx->end = chunk_value;

            ctx->next = &chunk->slots[0];
            ctx->end = &chunk->slots[HandleChunk::CellCount - 1];
            ctx->current_chunk = chunk;
        }
    }  // namespace native_handle_detail
}  // namespace cl
