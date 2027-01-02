#include "builtin_types/bigint.h"
#include "memory/root.h"

#include "builtin_types/float.h"
#include "builtin_types/int.h"
#include "builtin_types/int_base_format.h"
#include "builtin_types/tuple.h"
#include "object_model/function.h"
#include "object_model/shape_key.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <string>

using namespace cl;

namespace
{
    void expect_smi_view(int64_t value, signum_t expected_signum,
                         size_t expected_n_digits, digit_t expected_digit0,
                         digit_t expected_digit1)
    {
        SmiViewStorage storage;
        ConstBigIntView view = smi_bigint_view(value, &storage);

        EXPECT_EQ(expected_signum, view.signum);
        EXPECT_EQ(expected_n_digits, view.n_digits);
        EXPECT_EQ(expected_digit0, view.digits[0]);
        EXPECT_EQ(expected_digit1, view.digits[1]);
    }

    std::wstring int_value_decimal(Value value)
    {
        if(value.is_smi())
        {
            return std::to_wstring(value.get_smi());
        }
        BigInt *bigint = native_cast<BigInt>(value);
        return bigint_to_decimal_string(bigint->view());
    }

    void expect_pending_exception(ThreadState *thread,
                                  const wchar_t *class_name,
                                  const wchar_t *message)
    {
        ASSERT_TRUE(thread->has_pending_exception());
        ASSERT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        TValue<Exception> exception = thread->pending_exception_object();
        EXPECT_STREQ(class_name, exception.extract()
                                     ->get_shape()
                                     ->get_class()
                                     ->get_name()
                                     .extract()
                                     ->data);
        EXPECT_STREQ(
            message,
            cl::test::native_exception_message(exception).extract()->data);
    }
}  // namespace

TEST(BigInt, EvacuationPreservesSignAndTrailingDigits)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    constexpr std::array<digit_t, 5> digits{0x12345678, 0, 0xffffffff, 7,
                                            0x80000000};
    StackRoot<TValue<BigInt>> number(
        thread,
        make_heap_bigint(
            thread, TValue<ClassObject>::from_oop(context.vm().int_class()),
            {digits.size(), -1, digits.data()}));
    ASSERT_EQ(HeapGenerationState::Young, number.extract()->generation_state());
    for(int round = 0; round < 2; ++round)
    {
        auto before = reinterpret_cast<uintptr_t>(number.extract());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_NE(before, reinterpret_cast<uintptr_t>(number.extract()));
        EXPECT_EQ(HeapGenerationState::Old,
                  number.extract()->generation_state());
        auto view = number.extract()->view();
        ASSERT_EQ(digits.size(), view.n_digits);
        EXPECT_EQ(-1, view.signum);
        EXPECT_TRUE(std::equal(digits.begin(), digits.end(), view.digits));
    }
}

TEST(BigInt, SmiViewZeroViewIsCanonical) { expect_smi_view(0, 0, 0, 0, 0); }

TEST(BigInt, SmiViewPositiveViewIsLittleEndian)
{
    expect_smi_view(1, 1, 1, 1, 0);
    expect_smi_view(int64_t{1} << kDigitBits, 1, 2, 0, 1);
}

TEST(BigInt, SmiViewNegativeViewUsesMagnitudeDigits)
{
    expect_smi_view(-1, -1, 1, 1, 0);
    expect_smi_view(-(int64_t{1} << kDigitBits), -1, 2, 0, 1);
}

TEST(BigInt, SmiViewBoundaryViewsFitInTwoDigits)
{
    double_digit_t max_magnitude = static_cast<double_digit_t>(value_smi_max);
    expect_smi_view(value_smi_max, 1, 2, static_cast<digit_t>(max_magnitude),
                    static_cast<digit_t>(max_magnitude >> kDigitBits));

    double_digit_t min_magnitude = double_digit_t(-(value_smi_min + 1)) + 1;
    expect_smi_view(value_smi_min, -1, 2, static_cast<digit_t>(min_magnitude),
                    static_cast<digit_t>(min_magnitude >> kDigitBits));
}

TEST(BigInt, ScratchStartsAsCanonicalZeroWithInlineStorage)
{
    BigIntScratch scratch(2);

    ConstBigIntView view = scratch.view();
    EXPECT_EQ(0u, view.n_digits);
    EXPECT_EQ(0, view.signum);

    MutableBigIntView mutable_view = scratch.mutable_view();
    EXPECT_EQ(2u, mutable_view.capacity);
    EXPECT_EQ(0u, mutable_view.n_digits);
    EXPECT_EQ(0, mutable_view.signum);
    ASSERT_NE(nullptr, mutable_view.digits);
}

TEST(BigInt, ScratchUsesOverflowStorageForLargeCapacity)
{
    BigIntScratch scratch(16);
    MutableBigIntView mutable_view = scratch.mutable_view();

    EXPECT_EQ(16u, mutable_view.capacity);
    EXPECT_EQ(0u, mutable_view.n_digits);
    ASSERT_NE(nullptr, mutable_view.digits);
}

TEST(BigInt, NormalizeTrimsHighZeroDigits)
{
    digit_t digits[] = {7, 0, 0};

    EXPECT_FALSE(is_normalized_bigint_view(ConstBigIntView{3, 1, digits}));
    ConstBigIntView view = normalize_bigint_view(ConstBigIntView{3, 1, digits});

    EXPECT_EQ(1u, view.n_digits);
    EXPECT_EQ(1, view.signum);
    EXPECT_EQ(digits, view.digits);
    EXPECT_TRUE(is_normalized_bigint_view(view));
}

TEST(BigInt, NormalizeCanonicalizesZero)
{
    digit_t digits[] = {0, 0};

    EXPECT_FALSE(is_normalized_bigint_view(ConstBigIntView{2, -1, digits}));
    ConstBigIntView view =
        normalize_bigint_view(ConstBigIntView{2, -1, digits});

    EXPECT_EQ(0u, view.n_digits);
    EXPECT_EQ(0, view.signum);
    EXPECT_EQ(digits, view.digits);
    EXPECT_TRUE(is_normalized_bigint_view(view));
}

TEST(BigInt, IntSubclassSmallValuesRemainHeapBigInts)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(int64_t value:
        {int64_t(0), int64_t(1), int64_t(-1), value_smi_min, value_smi_max})
    {
        std::wstring source =
            L"class I(int): pass\nx = I(" + std::to_wstring(value) + L")\nx\n";
        StackRoot<Value> result(context.thread(),
                                context.run_file(source.c_str()));
        ASSERT_FALSE(result.value().is_exception_marker());
        ASSERT_TRUE(has_native_layout<BigInt>(result.value()));
        EXPECT_FALSE(result.value().is_smi());
        Expected<TValue<SMI>> converted =
            try_intlike_value_to_smi(context.thread(), result.value());
        ASSERT_TRUE(converted.has_value());
        EXPECT_EQ(value, converted.value().extract());
        EXPECT_EQ(value, bigint_to_smi(context.thread(),
                                       result.value().get_ptr<BigInt>()->view())
                             .value()
                             .extract());
        EXPECT_NE(context.vm().int_class(),
                  result.value().get_ptr<BigInt>()->get_shape()->get_class());
        EXPECT_EQ(0u, result.value()
                          .get_ptr<BigInt>()
                          ->get_shape()
                          ->get_inline_slot_capacity());
    }
}

TEST(BigInt, FinalizeReturnsSmiForSmallValues)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t digits[] = {123};

    Expected<Value> value =
        finalize_bigint(context.thread(), ConstBigIntView{1, 1, digits});

    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(Value::from_smi(123), value.value());
}

TEST(BigInt, BigIntToSmiConvertsSmallValue)
{
    test::VmTestContext context;
    digit_t digits[] = {123};

    Expected<TValue<SMI>> value =
        bigint_to_smi(context.thread(), ConstBigIntView{1, 1, digits});

    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(Value::from_smi(123), value.value().raw_value());
}

TEST(BigInt, BigIntToSmiRejectsOverflow)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    double_digit_t magnitude = static_cast<double_digit_t>(value_smi_max) + 1;
    digit_t digits[] = {static_cast<digit_t>(magnitude),
                        static_cast<digit_t>(magnitude >> kDigitBits)};

    Expected<TValue<SMI>> value =
        bigint_to_smi(context.thread(), ConstBigIntView{2, 1, digits});

    EXPECT_TRUE(value.has_exception());
    expect_pending_exception(context.thread(), L"OverflowError",
                             L"integer overflow");
}

TEST(BigInt, FinalizeReturnsHeapBigIntForNonSmiMagnitude)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    double_digit_t magnitude = static_cast<double_digit_t>(value_smi_max) + 1;
    digit_t digits[] = {static_cast<digit_t>(magnitude),
                        static_cast<digit_t>(magnitude >> kDigitBits)};

    Expected<Value> value =
        finalize_bigint(context.thread(), ConstBigIntView{2, 1, digits});

    ASSERT_TRUE(value.has_value());
    ASSERT_TRUE(has_native_layout<BigInt>(value.value()));
    BigInt *bigint = native_cast<BigInt>(value.value());
    ConstBigIntView view = bigint->view();
    EXPECT_EQ(2u, view.n_digits);
    EXPECT_EQ(1, view.signum);
    EXPECT_EQ(digits[0], view.digits[0]);
    EXPECT_EQ(digits[1], view.digits[1]);
    EXPECT_NE(digits, view.digits);
}

TEST(BigInt, BigIntFromInt64FinalizesToSmiWhenPossible)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<Value> value =
        int_value_from_int64(context.thread(), value_smi_min);

    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(Value::from_smi(value_smi_min), value.value());
}

TEST(BigInt, BigIntFromInt64CanProduceHeapBigInt)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<Value> value = int_value_from_int64(
        context.thread(), std::numeric_limits<int64_t>::min());

    ASSERT_TRUE(value.has_value());
    ASSERT_TRUE(has_native_layout<BigInt>(value.value()));
    BigInt *bigint = native_cast<BigInt>(value.value());
    ConstBigIntView view = bigint->view();
    EXPECT_EQ(2u, view.n_digits);
    EXPECT_EQ(-1, view.signum);
    EXPECT_EQ(0u, view.digits[0]);
    EXPECT_EQ(0x80000000u, view.digits[1]);
}

TEST(BigInt, BigIntToInt64ConvertsSignedBoundaryValues)
{
    test::VmTestContext context;
    digit_t max_digits[] = {0xffffffffu, 0x7fffffffu};
    digit_t min_digits[] = {0, 0x80000000u};

    Expected<int64_t> max =
        bigint_to_int64(context.thread(), ConstBigIntView{2, 1, max_digits});
    Expected<int64_t> min =
        bigint_to_int64(context.thread(), ConstBigIntView{2, -1, min_digits});

    ASSERT_TRUE(max.has_value());
    ASSERT_TRUE(min.has_value());
    EXPECT_EQ(std::numeric_limits<int64_t>::max(), max.value());
    EXPECT_EQ(std::numeric_limits<int64_t>::min(), min.value());
}

TEST(BigInt, IntValueFromDoubleTruncatesToSMI)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    struct Sample
    {
        double input;
        int64_t expected;
    };
    const Sample samples[] = {
        {0.0, 0},
        {-0.0, 0},
        {std::numeric_limits<double>::denorm_min(), 0},
        {-std::numeric_limits<double>::denorm_min(), 0},
        {0.9999999999999999, 0},
        {-0.9999999999999999, 0},
        {1.9999999999999998, 1},
        {-1.9999999999999998, -1},
        {0x1p53, int64_t{1} << 53},
        {0x1.fffffffffffffp57, value_smi_max - 31},
        {-0x1p58, value_smi_min},
    };
    for(const Sample &sample: samples)
    {
        SCOPED_TRACE(sample.input);
        auto result = int_value_from_double(context.thread(), sample.input);
        ASSERT_FALSE(result.has_exception());
        ASSERT_TRUE(result.value().is_smi());
        EXPECT_EQ(Value::from_smi(sample.expected), result.value());
    }
}

TEST(BigInt, IntValueFromDoubleBuildsExactLargeIntegers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    struct Sample
    {
        double input;
        const wchar_t *expected;
    };
    const Sample samples[] = {
        {0x1p58, L"288230376151711744"},
        {-0x1.0000000000001p58, L"-288230376151711808"},
        {0x1.fffffffffffffp62, L"9223372036854774784"},
        {-0x1p63, L"-9223372036854775808"},
        {0x1p63, L"9223372036854775808"},
        {-0x1.0000000000001p63, L"-9223372036854777856"},
        {0x1.0000000000001p64, L"18446744073709555712"},
        {1e20, L"100000000000000000000"},
        {1e100, L"1000000000000000015902891109759918046836080856394528138978132"
                L"7557747838772170381060813469985856815104"},
    };
    for(const Sample &sample: samples)
    {
        SCOPED_TRACE(sample.input);
        auto result = int_value_from_double(context.thread(), sample.input);
        ASSERT_FALSE(result.has_exception());
        ASSERT_TRUE(has_native_layout<BigInt>(result.value()));
        StackRoot<Value> value(context.thread(), result.value());
        EXPECT_EQ(std::wstring(sample.expected),
                  int_value_decimal(value.value()));
    }
}

TEST(BigInt, IntValueFromDoubleHandlesLargestFiniteValues)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    for(double input: {std::numeric_limits<double>::max(),
                       -std::numeric_limits<double>::max()})
    {
        auto result = int_value_from_double(context.thread(), input);
        ASSERT_FALSE(result.has_exception());
        ASSERT_TRUE(has_native_layout<BigInt>(result.value()));
        StackRoot<Value> value(context.thread(), result.value());
        ConstBigIntView view = value.value().get_ptr<BigInt>()->view();
        EXPECT_TRUE(is_normalized_bigint_view(view));
        ASSERT_EQ(32u, view.n_digits);
        EXPECT_EQ(input < 0 ? -1 : 1, view.signum);
        for(size_t idx = 0; idx < 30; ++idx)
        {
            EXPECT_EQ(0u, view.digits[idx]);
        }
        EXPECT_EQ(0xfffff800u, view.digits[30]);
        EXPECT_EQ(0xffffffffu, view.digits[31]);
    }
}

TEST(BigInt, IntValueFromDoubleRejectsNonFiniteValues)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    auto nan = int_value_from_double(context.thread(),
                                     std::numeric_limits<double>::quiet_NaN());
    EXPECT_TRUE(nan.has_exception());
    expect_pending_exception(context.thread(), L"ValueError",
                             L"cannot convert float NaN to integer");
    context.thread()->clear_pending_exception();
    for(double input: {std::numeric_limits<double>::infinity(),
                       -std::numeric_limits<double>::infinity()})
    {
        auto result = int_value_from_double(context.thread(), input);
        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(context.thread(), L"OverflowError",
                                 L"cannot convert float infinity to integer");
        context.thread()->clear_pending_exception();
    }
}

TEST(BigInt, BigIntToInt64RejectsOverflow)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t digits[] = {0, 0, 1};

    Expected<int64_t> value =
        bigint_to_int64(context.thread(), ConstBigIntView{3, 1, digits});

    EXPECT_TRUE(value.has_exception());
    expect_pending_exception(context.thread(), L"OverflowError",
                             L"integer overflow");
}

TEST(BigInt, BigIntToDoubleConvertsExactValues)
{
    test::VmTestContext context;
    digit_t zero[] = {0};
    digit_t one[] = {1};
    digit_t two_to_53[] = {0, 1u << 21};

    Expected<double> zero_result =
        bigint_to_double(context.thread(), ConstBigIntView{0, 0, zero});
    Expected<double> one_result =
        bigint_to_double(context.thread(), ConstBigIntView{1, 1, one});
    Expected<double> negative_one_result =
        bigint_to_double(context.thread(), ConstBigIntView{1, -1, one});
    Expected<double> two_to_53_result =
        bigint_to_double(context.thread(), ConstBigIntView{2, 1, two_to_53});

    ASSERT_TRUE(zero_result.has_value());
    ASSERT_TRUE(one_result.has_value());
    ASSERT_TRUE(negative_one_result.has_value());
    ASSERT_TRUE(two_to_53_result.has_value());
    EXPECT_DOUBLE_EQ(0.0, zero_result.value());
    EXPECT_DOUBLE_EQ(1.0, one_result.value());
    EXPECT_DOUBLE_EQ(-1.0, negative_one_result.value());
    EXPECT_DOUBLE_EQ(9007199254740992.0, two_to_53_result.value());
}

TEST(BigInt, BigIntToDoubleRoundsToNearestEven)
{
    test::VmTestContext context;
    digit_t tie_down[] = {1, 1u << 21};
    digit_t round_up[] = {3, 1u << 21};

    Expected<double> tie_down_result =
        bigint_to_double(context.thread(), ConstBigIntView{2, 1, tie_down});
    Expected<double> round_up_result =
        bigint_to_double(context.thread(), ConstBigIntView{2, 1, round_up});
    Expected<double> negative_round_up_result =
        bigint_to_double(context.thread(), ConstBigIntView{2, -1, round_up});

    ASSERT_TRUE(tie_down_result.has_value());
    ASSERT_TRUE(round_up_result.has_value());
    ASSERT_TRUE(negative_round_up_result.has_value());
    EXPECT_DOUBLE_EQ(9007199254740992.0, tie_down_result.value());
    EXPECT_DOUBLE_EQ(9007199254740996.0, round_up_result.value());
    EXPECT_DOUBLE_EQ(-9007199254740996.0, negative_round_up_result.value());
}

TEST(BigInt, BigIntToDoubleHandlesLargeFiniteAndOverflow)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t two_to_1023[32] = {};
    two_to_1023[31] = 0x80000000u;
    digit_t overflow_digits[32];
    std::fill_n(overflow_digits, 32, 0xffffffffu);

    Expected<double> finite =
        bigint_to_double(context.thread(), ConstBigIntView{32, 1, two_to_1023});
    Expected<double> negative_finite = bigint_to_double(
        context.thread(), ConstBigIntView{32, -1, two_to_1023});
    Expected<double> overflow = bigint_to_double(
        context.thread(), ConstBigIntView{32, 1, overflow_digits});

    ASSERT_TRUE(finite.has_value());
    ASSERT_TRUE(negative_finite.has_value());
    EXPECT_DOUBLE_EQ(8.98846567431158e307, finite.value());
    EXPECT_DOUBLE_EQ(-8.98846567431158e307, negative_finite.value());
    EXPECT_TRUE(overflow.has_exception());
    expect_pending_exception(context.thread(), L"OverflowError",
                             L"int too large to convert to float");
}

TEST(BigInt, BigIntNegateFinalizesToSmiOrHeapBigInt)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t small_digits[] = {1};
    digit_t large_digits[] = {0, 0, 1};

    Expected<Value> small =
        bigint_negate(context.thread(), ConstBigIntView{1, -1, small_digits});
    Expected<Value> large =
        bigint_negate(context.thread(), ConstBigIntView{3, 1, large_digits});

    ASSERT_TRUE(small.has_value());
    EXPECT_EQ(Value::from_smi(1), small.value());
    ASSERT_TRUE(large.has_value());
    ASSERT_TRUE(has_native_layout<BigInt>(large.value()));
    BigInt *bigint = native_cast<BigInt>(large.value());
    ConstBigIntView view = bigint->view();
    EXPECT_EQ(3u, view.n_digits);
    EXPECT_EQ(-1, view.signum);
    EXPECT_EQ(0u, view.digits[0]);
    EXPECT_EQ(0u, view.digits[1]);
    EXPECT_EQ(1u, view.digits[2]);
}

TEST(BigInt, DecimalStringFormatsZero)
{
    digit_t digits[] = {0};

    EXPECT_EQ(std::wstring(L"0"),
              bigint_to_decimal_string(ConstBigIntView{0, 0, digits}));
}

TEST(BigInt, DecimalStringFormatsSmiBoundaryMagnitude)
{
    double_digit_t magnitude = static_cast<double_digit_t>(value_smi_max);
    digit_t digits[] = {static_cast<digit_t>(magnitude),
                        static_cast<digit_t>(magnitude >> kDigitBits)};

    EXPECT_EQ(std::to_wstring(value_smi_max),
              bigint_to_decimal_string(ConstBigIntView{2, 1, digits}));
}

TEST(BigInt, DecimalStringFormatsInt64MinHeapBigInt)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Expected<Value> value = int_value_from_int64(
        context.thread(), std::numeric_limits<int64_t>::min());
    ASSERT_TRUE(value.has_value());
    BigInt *bigint = native_cast<BigInt>(value.value());

    EXPECT_EQ(std::to_wstring(std::numeric_limits<int64_t>::min()),
              bigint_to_decimal_string(bigint->view()));
}

TEST(BigInt, DecimalStringFormatsLargePositiveAndNegativeValues)
{
    digit_t digits[] = {0, 0, 1};

    EXPECT_EQ(std::wstring(L"18446744073709551616"),
              bigint_to_decimal_string(ConstBigIntView{3, 1, digits}));
    EXPECT_EQ(std::wstring(L"-18446744073709551616"),
              bigint_to_decimal_string(ConstBigIntView{3, -1, digits}));
}

TEST(BigInt, PowerOfTwoStringsFormatNormalizedPayloads)
{
    test::VmTestContext context;
    digit_t digits[] = {0x89abcdefu, 0x01234567u, 1};
    struct Case
    {
        size_t n_digits;
        signum_t signum;
        const wchar_t *expected[3];
    };
    const Case cases[] = {
        {0, 0, {L"0b0", L"0o0", L"0x0"}},
        {1,
         1,
         {L"0b10001001101010111100110111101111", L"0o21152746757",
          L"0x89abcdef"}},
        {1,
         -1,
         {L"-0b10001001101010111100110111101111", L"-0o21152746757",
          L"-0x89abcdef"}},
        {2,
         1,
         {L"0b100100011010001010110011110001001101010111100110111101111",
          L"0o4432126361152746757", L"0x123456789abcdef"}},
        {2,
         -1,
         {L"-0b100100011010001010110011110001001101010111100110111101111",
          L"-0o4432126361152746757", L"-0x123456789abcdef"}},
        {3,
         1,
         {L"0b1000000010010001101000101011001111000100110101011110011011110111"
          L"1",
          L"0o2004432126361152746757", L"0x10123456789abcdef"}},
        {3,
         -1,
         {L"-0b1000000010010001101000101011001111000100110101011110011011110111"
          L"1",
          L"-0o2004432126361152746757", L"-0x10123456789abcdef"}},
    };
    for(const Case &entry: cases)
    {
        auto check = [&]<unsigned DigitBits>(size_t index) {
            int_format_detail::GrowableBuffer output;
            auto text = int_format_detail::format_power_of_two<DigitBits>(
                context.thread(),
                int_format_detail::BigIntMagnitude(
                    ConstBigIntView{entry.n_digits, entry.signum, digits}),
                output);
            ASSERT_TRUE(text.has_value());
            EXPECT_EQ(std::wstring_view(entry.expected[index]), text.value());
        };
        check.template operator()<1>(0);
        check.template operator()<3>(1);
        check.template operator()<4>(2);
    }
}

TEST(BigInt, IntegerFormattingInputAndBufferChoicesAreIndependent)
{
    test::VmTestContext context;
    using namespace int_format_detail;
    auto check = [&context]<unsigned DigitBits>() {
        // Exercise the asymmetric SMI endpoint and the full fixed capacity.
        SmiMagnitude smi(value_smi_min);
        SmiViewStorage storage;
        BigIntMagnitude bigint(smi_bigint_view(value_smi_min, &storage));
        FixedBuffer<max_smi_result_chars<DigitBits>> fixed_smi;
        FixedBuffer<max_smi_result_chars<DigitBits>> fixed_bigint;
        GrowableBuffer growable_smi;
        GrowableBuffer growable_bigint;
        auto a =
            format_power_of_two<DigitBits>(context.thread(), smi, fixed_smi);
        auto b = format_power_of_two<DigitBits>(context.thread(), bigint,
                                                fixed_bigint);
        auto c =
            format_power_of_two<DigitBits>(context.thread(), smi, growable_smi);
        auto d = format_power_of_two<DigitBits>(context.thread(), bigint,
                                                growable_bigint);
        ASSERT_TRUE(a.has_value());
        ASSERT_TRUE(b.has_value());
        ASSERT_TRUE(c.has_value());
        ASSERT_TRUE(d.has_value());
        EXPECT_EQ(a.value(), b.value());
        EXPECT_EQ(a.value(), c.value());
        EXPECT_EQ(a.value(), d.value());
        EXPECT_EQ(max_smi_result_chars<DigitBits>, a.value().size());
    };
    check.template operator()<1>();
    check.template operator()<3>();
    check.template operator()<4>();
}

TEST(BigInt, IntegerFormattingReusesGrowableStorageWithoutStaleText)
{
    test::VmTestContext context;
    using namespace int_format_detail;
    GrowableBuffer output;
    auto large = format_power_of_two<1>(context.thread(),
                                        SmiMagnitude(value_smi_min), output);
    ASSERT_TRUE(large.has_value());
    wchar_t *storage = output.data();
    const size_t capacity = large.value().size();
    std::fill_n(storage, capacity, L'?');

    auto zero =
        format_power_of_two<3>(context.thread(), SmiMagnitude(0), output);
    ASSERT_TRUE(zero.has_value());
    EXPECT_EQ(storage, output.data());
    EXPECT_EQ(std::wstring_view(L"0o0"), zero.value());
    // Regrowing within capacity must not initialize the retained allocation.
    output.resize(capacity);
    EXPECT_EQ(storage, output.data());
    for(size_t idx = 3; idx < capacity; ++idx)
    {
        EXPECT_EQ(L'?', output.data()[idx]);
    }
    auto negative =
        format_power_of_two<4>(context.thread(), SmiMagnitude(-35), output);
    ASSERT_TRUE(negative.has_value());
    EXPECT_EQ(std::wstring_view(L"-0x23"), negative.value());
}

TEST(BigInt, IntegerFormattingRejectsInsufficientFixedBuffer)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    int_format_detail::FixedBuffer<2> output;
    auto text = int_format_detail::format_power_of_two<1>(
        context.thread(), int_format_detail::SmiMagnitude(0), output);
    EXPECT_TRUE(text.has_exception());
    expect_pending_exception(context.thread(), L"OverflowError",
                             L"int too large to format");
}

TEST(BigInt, AbsMulAddU32WritesNormalizedMagnitude)
{
    digit_t digits[] = {0xffffffffu};
    BigIntScratch scratch(2);
    MutableBigIntView dest = scratch.mutable_view();

    bigint_abs_mul_add_u32(&dest, ConstBigIntView{1, 1, digits}, 10, 9);

    EXPECT_EQ(2u, dest.n_digits);
    EXPECT_EQ(1, dest.signum);
    EXPECT_EQ(0xffffffffu, dest.digits[0]);
    EXPECT_EQ(9u, dest.digits[1]);
}

TEST(BigInt, AddPropagatesCarryToHeapBigInt)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t left[] = {0xffffffffu, 0xffffffffu};
    digit_t right[] = {1};

    Expected<Value> result =
        bigint_add(context.thread(), ConstBigIntView{2, 1, left},
                   ConstBigIntView{1, 1, right});

    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(has_native_layout<BigInt>(result.value()));
    ConstBigIntView view = native_cast<BigInt>(result.value())->view();
    EXPECT_EQ(3u, view.n_digits);
    EXPECT_EQ(1, view.signum);
    EXPECT_EQ(0u, view.digits[0]);
    EXPECT_EQ(0u, view.digits[1]);
    EXPECT_EQ(1u, view.digits[2]);
}

TEST(BigInt, SubBorrowsAndDemotesTrimmedResult)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t left[] = {0, 1};
    digit_t right[] = {1};

    Expected<Value> result =
        bigint_sub(context.thread(), ConstBigIntView{2, 1, left},
                   ConstBigIntView{1, 1, right});

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(Value::from_smi(0xffffffffLL), result.value());
}

TEST(BigInt, AddCombinesSignedMagnitudes)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t large[] = {5, 1};
    digit_t small[] = {7};

    Expected<Value> positive =
        bigint_add(context.thread(), ConstBigIntView{2, 1, large},
                   ConstBigIntView{1, -1, small});
    Expected<Value> negative =
        bigint_add(context.thread(), ConstBigIntView{1, 1, small},
                   ConstBigIntView{2, -1, large});

    ASSERT_TRUE(positive.has_value());
    ASSERT_TRUE(negative.has_value());
    EXPECT_EQ(Value::from_smi(0xfffffffeLL), positive.value());
    EXPECT_EQ(Value::from_smi(-0xfffffffeLL), negative.value());
}

TEST(BigInt, AddCanonicalizesCancellationToZero)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t left[] = {3, 2};
    digit_t right[] = {3, 2};

    Expected<Value> result =
        bigint_add(context.thread(), ConstBigIntView{2, 1, left},
                   ConstBigIntView{2, -1, right});

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(Value::from_smi(0), result.value());
}

TEST(BigInt, SubUsesSignedRightOperand)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t left[] = {1};
    digit_t right[] = {2};

    Expected<Value> result =
        bigint_sub(context.thread(), ConstBigIntView{1, 1, left},
                   ConstBigIntView{1, 1, right});

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(Value::from_smi(-1), result.value());
}

TEST(BigInt, MulCanonicalizesZero)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t zero[] = {0};
    digit_t value[] = {7, 1};

    Expected<Value> result =
        bigint_mul(context.thread(), ConstBigIntView{0, 0, zero},
                   ConstBigIntView{2, -1, value});

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(Value::from_smi(0), result.value());
}

TEST(BigInt, MulTrimsUnusedHighDigit)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t left[] = {1};
    digit_t right[] = {1};

    Expected<Value> result =
        bigint_mul(context.thread(), ConstBigIntView{1, -1, left},
                   ConstBigIntView{1, -1, right});

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(Value::from_smi(1), result.value());
}

TEST(BigInt, MulPropagatesSingleDigitCarry)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t left[] = {0xffffffffu};
    digit_t right[] = {0xffffffffu};

    Expected<Value> result =
        bigint_mul(context.thread(), ConstBigIntView{1, -1, left},
                   ConstBigIntView{1, 1, right});

    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(has_native_layout<BigInt>(result.value()));
    ConstBigIntView view = native_cast<BigInt>(result.value())->view();
    EXPECT_EQ(2u, view.n_digits);
    EXPECT_EQ(-1, view.signum);
    EXPECT_EQ(1u, view.digits[0]);
    EXPECT_EQ(0xfffffffeu, view.digits[1]);
}

TEST(BigInt, MulAccumulatesMultiDigitProducts)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t left[] = {0xffffffffu, 1};
    digit_t right[] = {0xffffffffu, 1};

    Expected<Value> result =
        bigint_mul(context.thread(), ConstBigIntView{2, 1, left},
                   ConstBigIntView{2, -1, right});

    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(has_native_layout<BigInt>(result.value()));
    ConstBigIntView view = native_cast<BigInt>(result.value())->view();
    EXPECT_EQ(3u, view.n_digits);
    EXPECT_EQ(-1, view.signum);
    EXPECT_EQ(1u, view.digits[0]);
    EXPECT_EQ(0xfffffffcu, view.digits[1]);
    EXPECT_EQ(3u, view.digits[2]);
}

TEST(BigInt, FloorDivUsesPythonSignedSemantics)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t large[] = {0, 0, 1};
    digit_t three[] = {3};

    Expected<Value> positive =
        bigint_floor_div(context.thread(), ConstBigIntView{3, 1, large},
                         ConstBigIntView{1, 1, three});
    Expected<Value> negative_dividend =
        bigint_floor_div(context.thread(), ConstBigIntView{3, -1, large},
                         ConstBigIntView{1, 1, three});
    Expected<Value> negative_divisor =
        bigint_floor_div(context.thread(), ConstBigIntView{3, 1, large},
                         ConstBigIntView{1, -1, three});
    Expected<Value> both_negative =
        bigint_floor_div(context.thread(), ConstBigIntView{3, -1, large},
                         ConstBigIntView{1, -1, three});

    ASSERT_TRUE(positive.has_value());
    ASSERT_TRUE(negative_dividend.has_value());
    ASSERT_TRUE(negative_divisor.has_value());
    ASSERT_TRUE(both_negative.has_value());
    EXPECT_EQ(L"6148914691236517205", int_value_decimal(positive.value()));
    EXPECT_EQ(L"-6148914691236517206",
              int_value_decimal(negative_dividend.value()));
    EXPECT_EQ(L"-6148914691236517206",
              int_value_decimal(negative_divisor.value()));
    EXPECT_EQ(L"6148914691236517205", int_value_decimal(both_negative.value()));
}

TEST(BigInt, ModUsesDivisorSign)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t large[] = {0, 0, 1};
    digit_t three[] = {3};

    Expected<Value> positive =
        bigint_mod(context.thread(), ConstBigIntView{3, 1, large},
                   ConstBigIntView{1, 1, three});
    Expected<Value> negative_dividend =
        bigint_mod(context.thread(), ConstBigIntView{3, -1, large},
                   ConstBigIntView{1, 1, three});
    Expected<Value> negative_divisor =
        bigint_mod(context.thread(), ConstBigIntView{3, 1, large},
                   ConstBigIntView{1, -1, three});
    Expected<Value> both_negative =
        bigint_mod(context.thread(), ConstBigIntView{3, -1, large},
                   ConstBigIntView{1, -1, three});

    ASSERT_TRUE(positive.has_value());
    ASSERT_TRUE(negative_dividend.has_value());
    ASSERT_TRUE(negative_divisor.has_value());
    ASSERT_TRUE(both_negative.has_value());
    EXPECT_EQ(Value::from_smi(1), positive.value());
    EXPECT_EQ(Value::from_smi(2), negative_dividend.value());
    EXPECT_EQ(Value::from_smi(-2), negative_divisor.value());
    EXPECT_EQ(Value::from_smi(-1), both_negative.value());
}

TEST(BigInt, FloorDivAndModRejectZeroDivisor)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t value[] = {1};
    digit_t zero[] = {0};

    Expected<Value> quotient =
        bigint_floor_div(context.thread(), ConstBigIntView{1, 1, value},
                         ConstBigIntView{0, 0, zero});
    ASSERT_TRUE(quotient.has_exception());
    expect_pending_exception(context.thread(), L"ZeroDivisionError",
                             L"division by zero");
    context.thread()->clear_pending_exception();

    Expected<Value> remainder =
        bigint_mod(context.thread(), ConstBigIntView{1, 1, value},
                   ConstBigIntView{0, 0, zero});
    ASSERT_TRUE(remainder.has_exception());
    expect_pending_exception(context.thread(), L"ZeroDivisionError",
                             L"division by zero");
}

TEST(BigInt, FloorDivAndModDemoteExactSmallResults)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t large[] = {0, 0, 1};

    Expected<Value> quotient =
        bigint_floor_div(context.thread(), ConstBigIntView{3, 1, large},
                         ConstBigIntView{3, 1, large});
    Expected<Value> remainder =
        bigint_mod(context.thread(), ConstBigIntView{3, 1, large},
                   ConstBigIntView{3, 1, large});

    ASSERT_TRUE(quotient.has_value());
    ASSERT_TRUE(remainder.has_value());
    EXPECT_EQ(Value::from_smi(1), quotient.value());
    EXPECT_EQ(Value::from_smi(0), remainder.value());
}

TEST(BigInt, LeftShiftPromotesAndPreservesSign)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t positive[] = {1};
    digit_t negative[] = {1};

    Expected<Value> positive_result =
        bigint_lshift(context.thread(), ConstBigIntView{1, 1, positive}, 64);
    Expected<Value> negative_result =
        bigint_lshift(context.thread(), ConstBigIntView{1, -1, negative}, 33);

    ASSERT_TRUE(positive_result.has_value());
    ASSERT_TRUE(negative_result.has_value());
    EXPECT_EQ(L"18446744073709551616",
              int_value_decimal(positive_result.value()));
    EXPECT_EQ(L"-8589934592", int_value_decimal(negative_result.value()));
}

TEST(BigInt, RightShiftUsesArithmeticFloorSemantics)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t positive[] = {0, 0, 1};
    digit_t negative_exact[] = {0, 0, 1};
    digit_t negative_round[] = {1, 0, 1};

    Expected<Value> positive_result =
        bigint_rshift(context.thread(), ConstBigIntView{3, 1, positive}, 64);
    Expected<Value> negative_exact_result = bigint_rshift(
        context.thread(), ConstBigIntView{3, -1, negative_exact}, 64);
    Expected<Value> negative_round_result = bigint_rshift(
        context.thread(), ConstBigIntView{3, -1, negative_round}, 64);
    Expected<Value> negative_large_shift = bigint_rshift(
        context.thread(), ConstBigIntView{3, -1, negative_round}, 200);

    ASSERT_TRUE(positive_result.has_value());
    ASSERT_TRUE(negative_exact_result.has_value());
    ASSERT_TRUE(negative_round_result.has_value());
    ASSERT_TRUE(negative_large_shift.has_value());
    EXPECT_EQ(Value::from_smi(1), positive_result.value());
    EXPECT_EQ(Value::from_smi(-1), negative_exact_result.value());
    EXPECT_EQ(Value::from_smi(-2), negative_round_result.value());
    EXPECT_EQ(Value::from_smi(-1), negative_large_shift.value());
}

TEST(BigInt, InvertUsesInfiniteTwosComplementSemantics)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t positive[] = {0, 0, 1};
    digit_t negative[] = {0, 0, 1};

    Expected<Value> positive_result =
        bigint_invert(context.thread(), ConstBigIntView{3, 1, positive});
    Expected<Value> negative_result =
        bigint_invert(context.thread(), ConstBigIntView{3, -1, negative});

    ASSERT_TRUE(positive_result.has_value());
    ASSERT_TRUE(negative_result.has_value());
    EXPECT_EQ(L"-18446744073709551617",
              int_value_decimal(positive_result.value()));
    EXPECT_EQ(L"18446744073709551615",
              int_value_decimal(negative_result.value()));
}

TEST(BigInt, BitwiseOpsUseInfiniteTwosComplementSemantics)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    digit_t two_to_64[] = {0, 0, 1};
    digit_t low_mask[] = {255};
    digit_t negative_mask[] = {255};
    digit_t small[] = {3};

    Expected<Value> or_positive =
        bigint_or(context.thread(), ConstBigIntView{3, 1, two_to_64},
                  ConstBigIntView{1, 1, small});
    Expected<Value> and_mixed =
        bigint_and(context.thread(), ConstBigIntView{3, -1, two_to_64},
                   ConstBigIntView{1, 1, low_mask});
    Expected<Value> or_mixed =
        bigint_or(context.thread(), ConstBigIntView{3, -1, two_to_64},
                  ConstBigIntView{1, 1, low_mask});
    Expected<Value> xor_mixed =
        bigint_xor(context.thread(), ConstBigIntView{3, -1, two_to_64},
                   ConstBigIntView{1, 1, low_mask});
    Expected<Value> and_negative =
        bigint_and(context.thread(), ConstBigIntView{3, -1, two_to_64},
                   ConstBigIntView{1, -1, negative_mask});

    ASSERT_TRUE(or_positive.has_value());
    ASSERT_TRUE(and_mixed.has_value());
    ASSERT_TRUE(or_mixed.has_value());
    ASSERT_TRUE(xor_mixed.has_value());
    ASSERT_TRUE(and_negative.has_value());
    EXPECT_EQ(L"18446744073709551619", int_value_decimal(or_positive.value()));
    EXPECT_EQ(Value::from_smi(0), and_mixed.value());
    EXPECT_EQ(L"-18446744073709551361", int_value_decimal(or_mixed.value()));
    EXPECT_EQ(L"-18446744073709551361", int_value_decimal(xor_mixed.value()));
    EXPECT_EQ(L"-18446744073709551616",
              int_value_decimal(and_negative.value()));
}

TEST(BigInt, CompareBigIntViewsUsesSignedMagnitude)
{
    digit_t one[] = {1};
    digit_t two[] = {2};
    digit_t high[] = {0, 1};

    EXPECT_EQ(0, compare_bigint(ConstBigIntView{1, 1, one},
                                ConstBigIntView{1, 1, one}));
    EXPECT_LT(
        compare_bigint(ConstBigIntView{1, 1, one}, ConstBigIntView{1, 1, two}),
        0);
    EXPECT_GT(
        compare_bigint(ConstBigIntView{2, 1, high}, ConstBigIntView{1, 1, two}),
        0);
    EXPECT_LT(compare_bigint(ConstBigIntView{1, -1, two},
                             ConstBigIntView{1, -1, one}),
              0);
    EXPECT_LT(
        compare_bigint(ConstBigIntView{1, -1, one}, ConstBigIntView{0, 0, one}),
        0);
    EXPECT_GT(
        compare_bigint(ConstBigIntView{1, 1, one}, ConstBigIntView{0, 0, one}),
        0);
}

TEST(BigInt, IntlikeValueToSmiAcceptsInlineIntegersAndBool)
{
    test::VmTestContext context;
    for(Value input:
        {Value::from_smi(-7), Value::from_smi(0),
         Value::from_smi(value_smi_max), Value::False(), Value::True()})
    {
        Expected<TValue<SMI>> result =
            try_intlike_value_to_smi(context.thread(), input);
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(input.is_bool() ? (input == Value::True() ? 1 : 0)
                                  : input.get_smi(),
                  result.value().extract());
    }
}

TEST(BigInt, IntlikeValueToSmiRejectsNonIntegersWithRequestedMessage)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    EXPECT_TRUE(try_intlike_value_to_smi(context.thread(), Value::None())
                    .has_exception());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"expected an integer");
    context.thread()->clear_pending_exception();
    EXPECT_TRUE(try_intlike_value_to_smi(context.thread(), Value::None(),
                                         L"custom integer error")
                    .has_exception());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"custom integer error");
}

TEST(BigInt, ExactIntValueToSmiExcludesBool)
{
    test::VmTestContext context;
    TValue<SMI> bool_smi = TValue<SMI>::from_smi(7);
    Expected<IntToSmiStatus> bool_result =
        try_exact_int_value_to_smi(context.thread(), Value::True(), &bool_smi);

    ASSERT_TRUE(bool_result.has_value());
    EXPECT_EQ(IntToSmiStatus::NotInt, bool_result.value());
    EXPECT_EQ(7, bool_smi.extract());
}

TEST(BigInt, BigIntFromUint64PreservesUnsignedBoundaries)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    const uint64_t inputs[] = {0,
                               1,
                               static_cast<uint64_t>(value_smi_max),
                               static_cast<uint64_t>(value_smi_max) + 1,
                               uint64_t{1} << 63,
                               std::numeric_limits<uint64_t>::max()};
    for(uint64_t input: inputs)
    {
        Expected<Value> result = int_value_from_uint64(context.thread(), input);
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(input <= static_cast<uint64_t>(value_smi_max),
                  result.value().is_smi());
        EXPECT_EQ(std::to_wstring(input), int_value_decimal(result.value()));
    }
}

TEST(BigInt, LengthValidationAcceptsBoxedPayloadsThroughInt64Max)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(Value value: {Value::False(), Value::True(), Value::from_smi(0),
                      Value::from_smi(value_smi_max)})
    {
        auto result = validate_length_result(context.thread(), value);
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(value.is_bool() ? int64_t(value == Value::True())
                                  : value.get_smi(),
                  result.value());
    }
    StackRoot<Value> values(context.thread(), context.run_file(LR"(
class I(int):
    def __bool__(self):
        raise AssertionError
    def __index__(self):
        raise AssertionError
(I(0), I(1), I(2**58), I(2**63 - 1))
)"));
    ASSERT_TRUE(has_native_layout<Tuple>(values.value()));
    const int64_t expected[] = {0, 1, int64_t{1} << 58,
                                std::numeric_limits<int64_t>::max()};
    Tuple *tuple = values.value().get_ptr<Tuple>();
    ASSERT_EQ(std::size(expected), tuple->size());
    for(size_t idx = 0; idx < tuple->size(); ++idx)
    {
        ASSERT_TRUE(has_native_layout<BigInt>(tuple->item_unchecked(idx)));
        auto result = validate_length_result(context.thread(),
                                             tuple->item_unchecked(idx));
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(expected[idx], result.value());
    }
}

TEST(BigInt, LengthValidationRejectsInvalidNegativeAndOverflowResults)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    struct InvalidLength
    {
        const wchar_t *source;
        const wchar_t *exception;
    };
    const InvalidLength cases[] = {
        {L"None\n", L"TypeError"},
        {L"1.5\n", L"TypeError"},
        {L"'1'\n", L"TypeError"},
        {L"class Index:\n    def __index__(self): return 1\nIndex()\n",
         L"TypeError"},
        {L"-1\n", L"ValueError"},
        {L"class I(int): pass\nI(-1)\n", L"ValueError"},
        {L"-(2**100)\n", L"ValueError"},
        {L"2**63\n", L"OverflowError"},
        {L"2**100\n", L"OverflowError"},
    };
    for(const InvalidLength &test_case: cases)
    {
        SCOPED_TRACE(test_case.source);
        StackRoot<Value> value(context.thread(),
                               context.run_file(test_case.source));
        ASSERT_FALSE(value.value().is_exception_marker());
        auto result = validate_length_result(context.thread(), value.value());
        ASSERT_TRUE(result.has_exception());
        EXPECT_EQ(context.thread()->class_for_builtin_name(test_case.exception),
                  context.thread()
                      ->pending_exception_object()
                      .extract()
                      ->get_shape()
                      ->get_class());
        context.thread()->clear_pending_exception();
    }
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

TEST(BigInt, TrueDivisionRoundsTheRatioOnce)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    struct Case
    {
        const wchar_t *numerator;
        const wchar_t *denominator;
        double expected;
    };
    const Case cases[] = {
        {L"148584462635267220", L"42107047668565897", 0x1.c3ad78b9588f0p+1},
        {L"10**400", L"10**400", 1.0},
        {L"10**400", L"10**399", 10.0},
        {L"0", L"-(2**60)", -0.0},
        {L"1", L"2**1074", 0x1p-1074},
        {L"1", L"2**1075", 0.0},
        {L"-1", L"2**1075", -0.0},
        {L"3", L"2**1076", 0x1p-1074},
        {L"3", L"2**1075", 0x1p-1073},
        {L"2**53-1", L"2**1075", 0x1p-1022},
        {L"2**53+1", L"2**1075", 0x1p-1022},
        {L"(2**54-1)*2**970-1", L"1", 0x1.fffffffffffffp+1023},
    };
    for(const Case &test_case: cases)
    {
        SCOPED_TRACE(test_case.numerator);
        SCOPED_TRACE(test_case.denominator);
        StackRoot<Value> numerator(context.thread(),
                                   context.run_file(test_case.numerator));
        StackRoot<Value> denominator(context.thread(),
                                     context.run_file(test_case.denominator));
        SmiViewStorage numerator_storage;
        SmiViewStorage denominator_storage;
        auto result = bigint_true_divide(
            context.thread(),
            intlike_value_bigint_view(numerator.value(), &numerator_storage),
            intlike_value_bigint_view(denominator.value(),
                                      &denominator_storage));
        ASSERT_FALSE(result.has_exception());
        EXPECT_EQ(std::bit_cast<uint64_t>(test_case.expected),
                  std::bit_cast<uint64_t>(result.value()));
    }
    StackRoot<Value> huge(context.thread(), context.run_file(L"2**1024"));
    SmiViewStorage storage;
    auto overflow = bigint_true_divide(
        context.thread(), native_cast<BigInt>(huge.value())->view(),
        smi_bigint_view(1, &storage));
    ASSERT_TRUE(overflow.has_exception());
    expect_pending_exception(context.thread(), L"OverflowError",
                             L"integer division result too large for a float");
    context.thread()->clear_pending_exception();
    auto zero = bigint_true_divide(context.thread(),
                                   native_cast<BigInt>(huge.value())->view(),
                                   smi_bigint_view(0, &storage));
    ASSERT_TRUE(zero.has_exception());
    expect_pending_exception(context.thread(), L"ZeroDivisionError",
                             L"division by zero");
}

TEST(BigInt, TrueDivisionTrustedHandlersAndCacheReplay)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    struct Operand
    {
        const wchar_t *expression;
        double number;
    };
    const Operand operands[] = {
        {L"6", 6.0}, {L"True", 1.0}, {L"2**60", 0x1p60}, {L"2**61", 0x1p61}};
    StackRoot<Value> subclass(context.thread(),
                              context.run_file(L"class I(int): pass\nI(3)\n"));
    for(bool reflected: {false, true})
    {
        Value method = context.vm().int_class()->get_own_property(
            interned_string(context.thread(),
                            reflected ? L"__rtruediv__" : L"__truediv__"));
        auto resolver = method.get_ptr<Function>()
                            ->code_object.extract()
                            ->trusted_handler_resolver;
        ASSERT_NE(nullptr, resolver);
        for(auto order: {TrustedHandlerOperandOrder::Normal,
                         TrustedHandlerOperandOrder::Reflected})
        {
            bool reverse =
                reflected != (order == TrustedHandlerOperandOrder::Reflected);
            for(const Operand &left: operands)
            {
                for(const Operand &right: operands)
                {
                    SCOPED_TRACE(left.expression);
                    SCOPED_TRACE(right.expression);
                    StackRoot<Value> a(context.thread(),
                                       context.run_file(left.expression));
                    StackRoot<Value> b(context.thread(),
                                       context.run_file(right.expression));
                    auto resolution =
                        resolver(&context.vm(), ShapeKey::from_value(a.value()),
                                 ShapeKey::from_value(b.value()), order,
                                 TrustedHandlerArity::Binary);
                    ASSERT_TRUE(resolution.has_trusted_handler());
                    auto metadata = context.vm().trusted_handler_metadata(
                        erase_trusted_handler_target(resolution.binary()));
                    ASSERT_TRUE(metadata.has_value());
                    EXPECT_EQ(TrustedHandlerArity::Binary, metadata->arity);
                    EXPECT_EQ(TrustedHandlerEffects::Allocate |
                                  TrustedHandlerEffects::MayRaise,
                              metadata->effects);
                    EXPECT_EQ(reverse ? TrustedHandlerSemantics::RTrueDiv
                                      : TrustedHandlerSemantics::TrueDiv,
                              metadata->semantics);
                    double expected = reverse ? right.number / left.number
                                              : left.number / right.number;
                    for(int replay = 0; replay < 3; ++replay)
                    {
                        StackRoot<Value> result(
                            context.thread(),
                            resolution.binary()(context.thread(), a.value(),
                                                b.value()));
                        ASSERT_TRUE(has_native_layout<Float>(result.value()));
                        EXPECT_EQ(expected,
                                  native_cast<Float>(result.value())->value());
                    }
                    EXPECT_FALSE(resolver(&context.vm(),
                                          ShapeKey::from_value(a.value()),
                                          ShapeKey::from_value(b.value()),
                                          order, TrustedHandlerArity::Unary)
                                     .has_trusted_handler());
                    EXPECT_FALSE(
                        resolver(&context.vm(), ShapeKey::from_value(a.value()),
                                 ShapeKey::from_value(subclass.value()), order,
                                 TrustedHandlerArity::Binary)
                            .has_trusted_handler());
                }
            }
        }
    }

    StackRoot<TValue<Function>> function(
        context.thread(), TValue<Function>::from_value_assumed(context.run_file(
                              L"def divide(a, b): return a / b\ndivide\n")));
    StackRoot<Value> huge(context.thread(), context.run_file(L"10**400"));
    StackRoot<Value> larger(context.thread(), context.run_file(L"10**800"));
    for(const Operand &left: operands)
    {
        for(const Operand &right: operands)
        {
            StackRoot<Value> a(context.thread(),
                               context.run_file(left.expression));
            StackRoot<Value> b(context.thread(),
                               context.run_file(right.expression));
            for(int replay = 0; replay < 3; ++replay)
            {
                StackRoot<Value> result(
                    context.thread(),
                    context.thread()->call_clovervm_function(
                        function.value(), a.value(), b.value()));
                ASSERT_TRUE(has_native_layout<Float>(result.value()));
                EXPECT_EQ(left.number / right.number,
                          native_cast<Float>(result.value())->value());
            }
            const auto &caches = function.extract()
                                     ->code_object.extract()
                                     ->inline_caches.operator_caches;
            ASSERT_EQ(1u, caches.size());
            EXPECT_TRUE(
                caches[0].matches_reflectable_binary(a.value(), b.value()));
            EXPECT_FALSE(caches[0].trusted_handler.is_null());
        }
    }
    // Zero and overflow errors must propagate through already-warm handlers.
    for(int replay = 0; replay < 3; ++replay)
    {
        StackRoot<Value> success(
            context.thread(),
            context.thread()->call_clovervm_function(
                function.value(), Value::from_smi(3), Value::from_smi(2)));
        ASSERT_TRUE(has_native_layout<Float>(success.value()));
        Value zero = context.thread()->call_clovervm_function(
            function.value(), Value::from_smi(3), Value::from_smi(0));
        ASSERT_TRUE(zero.is_exception_marker());
        expect_pending_exception(context.thread(), L"ZeroDivisionError",
                                 L"division by zero");
        context.thread()->clear_pending_exception();
        StackRoot<Value> balanced(
            context.thread(),
            context.thread()->call_clovervm_function(
                function.value(), huge.value(), huge.value()));
        ASSERT_TRUE(has_native_layout<Float>(balanced.value()));
        Value overflow = context.thread()->call_clovervm_function(
            function.value(), larger.value(), huge.value());
        ASSERT_TRUE(overflow.is_exception_marker());
        expect_pending_exception(
            context.thread(), L"OverflowError",
            L"integer division result too large for a float");
        context.thread()->clear_pending_exception();
    }
}
