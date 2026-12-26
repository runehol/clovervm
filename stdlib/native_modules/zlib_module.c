#include <clovervm/native_module.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <zlib.h>

enum operation
{
    COMPRESS,
    DECOMPRESS
};

struct codec
{
    enum operation operation;
    int level;
    int wbits;
    uint8_t *output;
    size_t capacity;
    size_t used;
    int status;
};

static uInt window_size(size_t remaining)
{
    return remaining > UINT_MAX ? UINT_MAX : (uInt)remaining;
}

// Only native storage is allocated during the synchronous input borrow.
// The stream and all pointers into the input expire before we return.
static void run_codec(const uint8_t *input, size_t remaining, void *state)
{
    struct codec *codec = state;
    z_stream stream = {0};
    if(codec->operation == COMPRESS)
        codec->status = deflateInit2(&stream, codec->level, Z_DEFLATED,
                                     codec->wbits, 8, Z_DEFAULT_STRATEGY);
    else
        codec->status = inflateInit2(&stream, codec->wbits);
    if(codec->status != Z_OK)
        return;

    codec->output = malloc(codec->capacity);
    if(!codec->output)
        codec->status = Z_MEM_ERROR;
    while(codec->status == Z_OK)
    {
        if(stream.avail_in == 0 && remaining)
        {
            stream.avail_in = window_size(remaining);
            stream.next_in = (Bytef *)input;
            input += stream.avail_in;
            remaining -= stream.avail_in;
        }
        if(codec->used == codec->capacity)
        {
            if(codec->capacity > SIZE_MAX / 2)
            {
                codec->status = Z_MEM_ERROR;
                break;
            }
            size_t capacity = codec->capacity * 2;
            uint8_t *grown = realloc(codec->output, capacity);
            if(!grown)
            {
                codec->status = Z_MEM_ERROR;
                break;
            }
            codec->output = grown;
            codec->capacity = capacity;
        }
        uInt available = window_size(codec->capacity - codec->used);
        stream.next_out = codec->output + codec->used;
        stream.avail_out = available;
        if(codec->operation == COMPRESS)
            codec->status = deflate(&stream, remaining ? Z_NO_FLUSH : Z_FINISH);
        else
            codec->status = inflate(&stream, Z_NO_FLUSH);
        codec->used += available - stream.avail_out;
        // Z_STREAM_END completes the first member. Exhausted or truncated
        // input with no progress produces Z_BUF_ERROR on inflate.
    }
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
    return result;
}

static clover_handle compress_data(clover_context *ctx, clover_handle data,
                                   clover_handle level, clover_handle wbits)
{
    int64_t compression_level, window;
    if(clover_int_as_int64(ctx, level, &compression_level) !=
           CLOVER_STATUS_OK ||
       clover_int_as_int64(ctx, wbits, &window) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);
    if(compression_level < -1 || compression_level > 9 ||
       !((window >= 8 && window <= 15) || (window >= -15 && window <= -9)))
        return clover_int_from_int64(ctx, Z_STREAM_ERROR);
    struct codec codec = {.operation = COMPRESS,
                          .level = (int)compression_level,
                          .wbits = (int)window,
                          .capacity = 16384};
    return process(ctx, data, &codec);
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

CL_NATIVE_MODULE_EXPORT clover_status clover_module_init__zlib(
    clover_context *ctx, clover_native_module_builder *builder)
{
    (void)ctx;
    if(clover_module_add_function_3(builder, "compress", compress_data,
                                    "Compress stored binary data.") !=
       CLOVER_STATUS_OK)
        return CLOVER_STATUS_ERROR;
    return clover_module_add_function_3(builder, "decompress", decompress_data,
                                        "Decode one complete stream.");
}
