#include <clovervm/native_module.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <zlib.h>

enum operation
{
    COMPRESS,
    DECOMPRESS,
    INFLATE_RAW_AT,
    INFLATE_RAW_BOUNDED
};

struct codec
{
    enum operation operation;
    int level;
    int wbits;
    uint8_t *output;
    size_t capacity;
    size_t used;
    size_t offset;
    size_t input_end;
    size_t output_limit;
    int status;
};

static uInt window_size(size_t remaining)
{
    return remaining > UINT_MAX ? UINT_MAX : (uInt)remaining;
}

// Only native storage is allocated during the synchronous input borrow.
// The stream and all pointers into the input expire before we return.
static void run_codec(const uint8_t *input, size_t input_size, void *state)
{
    struct codec *codec = state;
    if(codec->offset > input_size)
    {
        codec->status = Z_STREAM_ERROR;
        return;
    }
    if(codec->offset)
        input += codec->offset;
    size_t remaining = input_size - codec->offset;
    z_stream stream = {0};
    if(codec->operation == COMPRESS)
        codec->status = deflateInit2(&stream, codec->level, Z_DEFLATED,
                                     codec->wbits, 8, Z_DEFAULT_STRATEGY);
    else
        codec->status = inflateInit2(&stream, codec->wbits);
    if(codec->status != Z_OK)
        return;

    if(codec->capacity)
    {
        codec->output = malloc(codec->capacity);
        if(!codec->output)
            codec->status = Z_MEM_ERROR;
    }
    const bool bounded = codec->operation == INFLATE_RAW_BOUNDED;
    uint8_t excess;
    while(codec->status == Z_OK)
    {
        if(stream.avail_in == 0 && remaining)
        {
            stream.avail_in = window_size(remaining);
            stream.next_in = input;
            input += stream.avail_in;
            remaining -= stream.avail_in;
        }
        const bool at_limit = bounded && codec->used == codec->output_limit;
        if(!at_limit && codec->used == codec->capacity)
        {
            size_t capacity;
            if(bounded &&
               codec->output_limit - codec->capacity < codec->capacity)
                capacity = codec->output_limit;
            else if(codec->capacity > SIZE_MAX / 2)
            {
                codec->status = Z_MEM_ERROR;
                break;
            }
            else
                capacity = codec->capacity * 2;
            uint8_t *grown = realloc(codec->output, capacity);
            if(!grown)
            {
                codec->status = Z_MEM_ERROR;
                break;
            }
            codec->output = grown;
            codec->capacity = capacity;
        }
        // A stream at the limit may still need to consume its end marker.
        // Give zlib a scratch byte so we can distinguish end from excess
        // output.
        uInt available =
            at_limit ? 1 : window_size(codec->capacity - codec->used);
        stream.next_out = at_limit ? &excess : codec->output + codec->used;
        stream.avail_out = available;
        if(codec->operation == COMPRESS)
            codec->status = deflate(&stream, remaining ? Z_NO_FLUSH : Z_FINISH);
        else
            codec->status = inflate(&stream, Z_NO_FLUSH);
        if(at_limit && stream.avail_out == 0)
        {
            codec->status = Z_BUF_ERROR;
            break;
        }
        codec->used += available - stream.avail_out;
        // Z_STREAM_END completes the first member. Exhausted or truncated
        // input with no progress produces Z_BUF_ERROR on inflate.
    }
    if((bounded || codec->operation == INFLATE_RAW_AT) &&
       codec->status == Z_STREAM_END)
        codec->input_end = input_size - remaining - stream.avail_in;
    int end_status = codec->operation == COMPRESS ? deflateEnd(&stream)
                                                  : inflateEnd(&stream);
    if(codec->status == Z_STREAM_END)
        codec->status = end_status;
}

static clover_handle process(clover_context *ctx, clover_handle data,
                             struct codec *codec)
{
    if(clover_byteslike_with_readonly_data(ctx, data, run_codec, codec) !=
       CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);

    // The managed wrapper translates integer statuses to Python exceptions.
    clover_handle result =
        codec->status == Z_OK
            ? clover_bytes_from_data(ctx, codec->output, codec->used)
            : clover_int_from_int64(ctx, codec->status);
    free(codec->output);
    if((codec->operation == INFLATE_RAW_AT ||
        codec->operation == INFLATE_RAW_BOUNDED) &&
       codec->status == Z_OK)
    {
        clover_handle end = clover_int_from_uint64(ctx, codec->input_end);
        return clover_tuple_from_pair(ctx, result, end);
    }
    return result;
}

static clover_handle deflate_data(clover_context *ctx, clover_handle data,
                                  int64_t level, int wbits)
{
    if(level < -1 || level > 9)
        return clover_int_from_int64(ctx, Z_STREAM_ERROR);
    struct codec codec = {.operation = COMPRESS,
                          .level = (int)level,
                          .wbits = wbits,
                          .capacity = 16384};
    return process(ctx, data, &codec);
}

static clover_handle compress_data(clover_context *ctx, clover_handle data,
                                   clover_handle level, clover_handle wbits)
{
    int64_t compression_level, window;
    if(clover_int_as_int64(ctx, level, &compression_level) !=
           CLOVER_STATUS_OK ||
       clover_int_as_int64(ctx, wbits, &window) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);
    if(!((window >= 8 && window <= 15) || (window >= -15 && window <= -9)))
        return clover_int_from_int64(ctx, Z_STREAM_ERROR);
    return deflate_data(ctx, data, compression_level, (int)window);
}

static clover_handle compress_gzip(clover_context *ctx, clover_handle data,
                                   clover_handle level)
{
    int64_t compression_level;
    if(clover_int_as_int64(ctx, level, &compression_level) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);
    return deflate_data(ctx, data, compression_level, MAX_WBITS + 16);
}

static clover_handle decompress_data(clover_context *ctx, clover_handle data,
                                     clover_handle wbits, clover_handle bufsize)
{
    int64_t window, hint;
    if(clover_int_as_int64(ctx, wbits, &window) != CLOVER_STATUS_OK ||
       clover_int_as_int64(ctx, bufsize, &hint) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);
    if(hint < 0)
        return clover_raise_value_error(ctx, "bufsize cannot be negative");
    if(window != 0 &&
       !((window >= 8 && window <= 15) || (window >= -15 && window <= -8)))
        return clover_int_from_int64(ctx, Z_STREAM_ERROR);
    // Bound the initial reservation only. A hint never limits output.
    size_t initial = hint > 1048576 ? 1048576 : (size_t)hint;
    struct codec codec = {.operation = DECOMPRESS,
                          .wbits = (int)window,
                          .capacity = initial ? initial : 1};
    return process(ctx, data, &codec);
}

static clover_handle inflate_raw_at(clover_context *ctx, clover_handle data,
                                    clover_handle start)
{
    uint64_t offset;
    if(clover_int_as_uint64(ctx, start, &offset) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);
    if(offset > SIZE_MAX)
        return clover_int_from_int64(ctx, Z_STREAM_ERROR);
    struct codec codec = {.operation = INFLATE_RAW_AT,
                          .wbits = -MAX_WBITS,
                          .capacity = 16384,
                          .offset = (size_t)offset};
    return process(ctx, data, &codec);
}

static clover_handle inflate_raw_bounded(clover_context *ctx,
                                         clover_handle data,
                                         clover_handle max_output)
{
    uint64_t limit;
    if(clover_int_as_uint64(ctx, max_output, &limit) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);
    if(limit > SIZE_MAX)
        return clover_int_from_int64(ctx, Z_STREAM_ERROR);
    struct codec codec = {.operation = INFLATE_RAW_BOUNDED,
                          .wbits = -MAX_WBITS,
                          .capacity = limit < 16384 ? (size_t)limit : 16384,
                          .output_limit = (size_t)limit};
    return process(ctx, data, &codec);
}

CL_NATIVE_MODULE_EXPORT clover_status clover_module_init__zlib(
    clover_context *ctx, clover_native_module_builder *builder)
{
    (void)ctx;
    if(clover_module_add_function_3(builder, "compress", compress_data,
                                    "Compress stored binary data.") !=
           CLOVER_STATUS_OK ||
       clover_module_add_function_3(builder, "decompress", decompress_data,
                                    "Decode one complete stream.") !=
           CLOVER_STATUS_OK ||
       clover_module_add_function_2(builder, "_compress_gzip", compress_gzip,
                                    "Compress one gzip member.") !=
           CLOVER_STATUS_OK ||
       clover_module_add_function_2(
           builder, "_inflate_raw_bounded", inflate_raw_bounded,
           "Decode a raw stream up to an output limit "
           "and return its input end offset.") != CLOVER_STATUS_OK)
        return CLOVER_STATUS_ERROR;
    return clover_module_add_function_2(
        builder, "_inflate_raw_at", inflate_raw_at,
        "Decode a raw stream at an offset and return its absolute end offset.");
}
