#include <clovervm/native_module.h>

#include <float.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

_Static_assert(CHAR_BIT == 8, "struct requires eight-bit bytes");
_Static_assert(sizeof(_Float16) == 2 && __FLT16_MANT_DIG__ == 11 &&
                   __FLT16_MIN_EXP__ == -13 && __FLT16_MAX_EXP__ == 16,
               "struct requires IEEE binary16");
_Static_assert(sizeof(float) == 4 && FLT_RADIX == 2 && FLT_MANT_DIG == 24 &&
                   FLT_MIN_EXP == -125 && FLT_MAX_EXP == 128,
               "struct requires IEEE binary32");
_Static_assert(sizeof(double) == 8 && DBL_MANT_DIG == 53 &&
                   DBL_MIN_EXP == -1021 && DBL_MAX_EXP == 1024,
               "struct requires IEEE binary64");

enum ieee_width
{
    IEEE_HALF = 2,
    IEEE_SINGLE = 4,
    IEEE_DOUBLE = 8
};

static const uint64_t double_exponent_mask = UINT64_C(0x7ff0000000000000);
static const uint64_t double_fraction_mask = UINT64_C(0x000fffffffffffff);

static bool read_width(clover_context *ctx, clover_handle value,
                       enum ieee_width *width)
{
    int64_t number;
    if(clover_int_as_int64(ctx, value, &number) != CLOVER_STATUS_OK)
        return false;
    if(number != IEEE_HALF && number != IEEE_SINGLE && number != IEEE_DOUBLE)
    {
        clover_raise_value_error(ctx, "invalid IEEE float width");
        return false;
    }
    *width = (enum ieee_width)number;
    return true;
}

static bool pack_narrow(double value, uint64_t bits, enum ieee_width width,
                        uint64_t *out)
{
    const unsigned fraction_bits = width == IEEE_HALF ? 10 : 23;
    const uint64_t infinity =
        width == IEEE_HALF ? UINT64_C(0x7c00) : UINT64_C(0x7f800000);
    const uint64_t sign = (bits >> 63) << (8 * width - 1);
    if((bits & double_exponent_mask) == double_exponent_mask)
    {
        const uint64_t fraction = bits & double_fraction_mask;
        uint64_t payload = fraction >> (52 - fraction_bits);
        if(fraction != 0 && payload == 0)
            payload = UINT64_C(1) << (fraction_bits - 1);
        *out = sign | infinity | payload;
        return true;
    }

    // At the midpoint beyond the largest finite value, ties round to
    // infinity. The narrower C cast is only used within its finite range.
    const double magnitude = sign == 0 ? value : -value;
    const double overflow = width == IEEE_HALF ? 65520.0 : 0x1.ffffffp127;
    if(magnitude >= overflow)
        return false;
    const double largest = width == IEEE_HALF ? 65504.0 : FLT_MAX;
    if(magnitude > largest)
    {
        *out = sign | (infinity - 1);
        return true;
    }

    if(width == IEEE_HALF)
    {
        const _Float16 half = (_Float16)value;
        uint16_t packed;
        memcpy(&packed, &half, sizeof(packed));
        *out = packed;
    }
    else
    {
        const float single = (float)value;
        uint32_t packed;
        memcpy(&packed, &single, sizeof(packed));
        *out = packed;
    }
    return true;
}

static double unpack_narrow(uint64_t bits, enum ieee_width width)
{
    const unsigned fraction_bits = width == IEEE_HALF ? 10 : 23;
    const uint64_t exponent_mask =
        width == IEEE_HALF ? UINT64_C(0x7c00) : UINT64_C(0x7f800000);
    if((bits & exponent_mask) == exponent_mask)
    {
        // Widen the special value as bits to preserve signaling NaNs.
        const uint64_t sign = (bits >> (8 * width - 1)) << 63;
        const uint64_t fraction = bits & ((UINT64_C(1) << fraction_bits) - 1);
        const uint64_t wide =
            sign | double_exponent_mask | (fraction << (52 - fraction_bits));
        double value;
        memcpy(&value, &wide, sizeof(value));
        return value;
    }
    if(width == IEEE_HALF)
    {
        const uint16_t packed = (uint16_t)bits;
        _Float16 half;
        memcpy(&half, &packed, sizeof(half));
        return (double)half;
    }
    const uint32_t packed = (uint32_t)bits;
    float single;
    memcpy(&single, &packed, sizeof(single));
    return (double)single;
}

static clover_handle pack_bits(clover_context *ctx, clover_handle value,
                               clover_handle width_arg)
{
    enum ieee_width width;
    double number;
    if(!read_width(ctx, width_arg, &width) ||
       clover_float_as_double(ctx, value, &number) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);

    uint64_t bits;
    memcpy(&bits, &number, sizeof(bits));
    if(width != IEEE_DOUBLE && !pack_narrow(number, bits, width, &bits))
        return clover_raise_overflow_error(
            ctx, width == IEEE_HALF ? "float too large to pack with e format"
                                    : "float too large to pack with f format");
    return clover_int_from_uint64(ctx, bits);
}

static clover_handle unpack_bits(clover_context *ctx, clover_handle value,
                                 clover_handle width_arg)
{
    enum ieee_width width;
    uint64_t bits;
    if(!read_width(ctx, width_arg, &width) ||
       clover_int_as_uint64(ctx, value, &bits) != CLOVER_STATUS_OK)
        return clover_propagate_error(ctx);

    double number;
    if(width == IEEE_DOUBLE)
        memcpy(&number, &bits, sizeof(number));
    else
    {
        if(bits >> (8 * width))
            return clover_raise_value_error(ctx,
                                            "bits exceed IEEE float width");
        number = unpack_narrow(bits, width);
    }
    return clover_float_from_double(ctx, number);
}

CL_NATIVE_MODULE_EXPORT clover_status clover_module_init__struct_ieee(
    clover_context *ctx, clover_native_module_builder *builder)
{
    (void)ctx;
    if(clover_module_add_function_2(builder, "pack_bits", pack_bits,
                                    "Encode a float as IEEE bits.") !=
       CLOVER_STATUS_OK)
        return CLOVER_STATUS_ERROR;
    return clover_module_add_function_2(builder, "unpack_bits", unpack_bits,
                                        "Decode IEEE bits as a float.");
}
