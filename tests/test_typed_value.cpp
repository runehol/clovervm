#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "object_model/typed_value.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"
#include <cstdint>
#include <gtest/gtest.h>
#include <type_traits>
#include <utility>

using namespace cl;

namespace
{
    static void expect_pending_exception(ThreadState *thread,
                                         const wchar_t *class_name,
                                         const wchar_t *message)
    {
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

    static Value require_smi_for_test(ThreadState *thread, Value value)
    {
        TValue<SMI> smi = CL_TRY(TValue<SMI>::from_value_or_raise(
            thread, value, L"TypeError", L"test expected an SMI"));
        return smi.raw_value();
    }

    static Expected<TValue<Bool>>
    require_smi_then_return_bool_for_test(ThreadState *thread, Value value)
    {
        (void)CL_TRY(TValue<SMI>::from_value_or_raise(
            thread, value, L"TypeError", L"test expected an SMI"));
        return Expected<TValue<Bool>>::ok(TValue<Bool>::True());
    }

    static Expected<int32_t>
    require_smi_then_return_int_for_test(ThreadState *thread, Value value)
    {
        (void)CL_TRY(TValue<SMI>::from_value_or_raise(
            thread, value, L"TypeError", L"test expected an SMI"));
        return Expected<int32_t>::ok(42);
    }

    struct NonTrivialPayload
    {
        explicit NonTrivialPayload(int _value) : value(_value) { ++live; }

        NonTrivialPayload(const NonTrivialPayload &other) : value(other.value)
        {
            ++live;
            ++copies;
        }

        NonTrivialPayload(NonTrivialPayload &&other) noexcept
            : value(other.value)
        {
            ++live;
            ++moves;
            other.value = -1;
        }

        NonTrivialPayload &operator=(const NonTrivialPayload &other)
        {
            value = other.value;
            ++copy_assigns;
            return *this;
        }

        NonTrivialPayload &operator=(NonTrivialPayload &&other) noexcept
        {
            value = other.value;
            other.value = -1;
            ++move_assigns;
            return *this;
        }

        ~NonTrivialPayload() { --live; }

        static void reset()
        {
            live = 0;
            copies = 0;
            moves = 0;
            copy_assigns = 0;
            move_assigns = 0;
        }

        int value;
        static int live;
        static int copies;
        static int moves;
        static int copy_assigns;
        static int move_assigns;
    };

    int NonTrivialPayload::live = 0;
    int NonTrivialPayload::copies = 0;
    int NonTrivialPayload::moves = 0;
    int NonTrivialPayload::copy_assigns = 0;
    int NonTrivialPayload::move_assigns = 0;
}  // namespace

TEST(StringPredicates, ExactStringAcceptsAllocatedAndInternedStrings)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<TValue<String>> allocated(
        context.thread(), context.thread()->make_object_value<String>(L"text"));
    EXPECT_TRUE(is_exact_string(context.thread(), allocated.raw_value()));
    EXPECT_TRUE(is_exact_string(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"").raw_value()));
    EXPECT_TRUE(is_exact_string(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"text").raw_value()));
}

TEST(StringPredicates, ExactStringRejectsSubclassesWithStringStorage)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> result(context.thread(), context.run_file(LR"(
class S(str): pass
class T(S): pass
s = S("text")
t = T("")
t.extra = 1
(s, t)
)"));
    ASSERT_FALSE(result.value().is_exception_marker());
    ASSERT_TRUE(has_native_layout<Tuple>(result.value()));
    Tuple *values = result.value().get_ptr<Tuple>();
    for(size_t i = 0; i < values->size(); ++i)
    {
        Value value = values->item_unchecked(i);
        EXPECT_TRUE(has_native_layout<String>(value));
        EXPECT_FALSE(is_exact_string(context.thread(), value));
    }
}

TEST(StringPredicates, ExactStringShapeIsCachedOnNewThreads)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<TValue<String>> value(
        context.thread(), context.thread()->make_object_value<String>(L"text"));
    ThreadState *thread = context.vm().make_new_thread();
    EXPECT_EQ(context.thread()->get_exact_string_shape(),
              thread->get_exact_string_shape());
    ThreadState::ActivationScope child_activation(thread);
    EXPECT_TRUE(is_exact_string(thread, value.raw_value()));
}

TEST(StringPredicates, ExactStringRejectsNonStrings)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> result(
        context.thread(),
        context.run_file(L"(None, True, False, 0, 1, 2**100, "
                         L"1.25, b'text', [], {}, (), str)\n"));
    ASSERT_FALSE(result.value().is_exception_marker());
    ASSERT_TRUE(has_native_layout<Tuple>(result.value()));
    Tuple *values = result.value().get_ptr<Tuple>();
    for(size_t i = 0; i < values->size(); ++i)
    {
        EXPECT_FALSE(
            is_exact_string(context.thread(), values->item_unchecked(i)))
            << i;
    }
    EXPECT_FALSE(is_exact_string(context.thread(), Value::not_present()));
    EXPECT_FALSE(is_exact_string(context.thread(), Value::exception_marker()));
    EXPECT_FALSE(is_exact_string(context.thread(), Value::NotImplemented()));
    EXPECT_FALSE(is_exact_string(context.thread(), Value::Ellipsis()));
}

TEST(TValue, SmiUsesSameBasicProtocolAsTValue)
{
    TValue<SMI> smi = TValue<SMI>::from_value_unchecked(Value::from_smi(42));

    static_assert(std::is_same_v<TValue<SMI>::semantic_type, SMI>);
    static_assert(!std::is_default_constructible_v<TValue<SMI>>);

    EXPECT_EQ(Value::from_smi(42), smi.raw_value());
}

TEST(TValue, SmiFactoryAndExtractUseTrait)
{
    TValue<SMI> smi = TValue<SMI>::from_smi(42);

    EXPECT_EQ(Value::from_smi(42), smi.raw_value());
    EXPECT_EQ(42, smi.extract());
}

TEST(TValue, ClIntAcceptsCurrentIntegerRepresentation)
{
    TValue<CLInt> integer = TValue<CLInt>::from_smi(42);

    EXPECT_EQ(Value::from_smi(42), integer.raw_value());
}

TEST(TValue, StringRoundTripsObjectPointer)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *string = context.thread()->make_internal_raw<String>(L"v2");
    TValue<String> typed_string =
        TValue<String>::from_value_unchecked(Value::from_oop(string));

    EXPECT_EQ(Value::from_oop(string), typed_string.raw_value());
}

TEST(TValue, OopFactoryAndExtractUseNativeLayoutTrait)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *string = context.thread()->make_internal_raw<String>(L"hello");
    TValue<String> typed_string = TValue<String>::from_oop(string);

    EXPECT_EQ(Value::from_oop(string), typed_string.raw_value());
    EXPECT_EQ(string, typed_string.extract());
    EXPECT_STREQ(L"hello", typed_string.extract()->data);
}

TEST(TValue, CheckedConstructionReturnsExpectedSuccess)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *string = context.thread()->make_internal_raw<String>(L"v2");
    Expected<TValue<String>> typed_string = TValue<String>::from_value_checked(
        context.thread(), Value::from_oop(string));

    ASSERT_TRUE(typed_string.has_value());
    EXPECT_EQ(string, typed_string.value().extract());
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

TEST(TValue, CheckedConstructionSetsTypeErrorOnFailure)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<TValue<String>> typed_string = TValue<String>::from_value_checked(
        context.thread(), Value::from_smi(42));

    EXPECT_TRUE(typed_string.has_exception());
    EXPECT_TRUE(typed_string.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"invalid typed value construction for str");
}

TEST(TValue, CheckedSmiConstructionNamesTargetTypeOnFailure)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<TValue<SMI>> smi =
        TValue<SMI>::from_value_checked(context.thread(), Value::True());

    EXPECT_TRUE(smi.has_exception());
    EXPECT_TRUE(smi.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"invalid typed value construction for SMI");
}

TEST(TValue, NoneFactoryAndCheckedConstructionUseNoneSingleton)
{
    test::VmTestContext context;
    TValue<None> none = TValue<None>::None();

    static_assert(std::is_same_v<TValue<None>::semantic_type, None>);

    EXPECT_EQ(Value::None(), none.raw_value());

    Expected<TValue<None>> checked =
        TValue<None>::from_value_checked(context.thread(), Value::None());
    ASSERT_TRUE(checked.has_value());
    EXPECT_EQ(Value::None(), checked.value().raw_value());
}

TEST(TValue, CheckedNoneConstructionNamesTargetTypeOnFailure)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<TValue<None>> none =
        TValue<None>::from_value_checked(context.thread(), Value::from_smi(42));

    EXPECT_TRUE(none.has_exception());
    EXPECT_TRUE(none.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"invalid typed value construction for None");
}

TEST(TValue, BoolFactoriesAndExtractUseBoolSingletons)
{
    TValue<Bool> true_value = TValue<Bool>::True();
    TValue<Bool> false_value = TValue<Bool>::False();
    TValue<Bool> from_bool = TValue<Bool>::from_bool(true);

    static_assert(std::is_same_v<TValue<Bool>::semantic_type, Bool>);

    EXPECT_EQ(Value::True(), true_value.raw_value());
    EXPECT_EQ(Value::False(), false_value.raw_value());
    EXPECT_EQ(Value::True(), from_bool.raw_value());
    EXPECT_TRUE(true_value.extract());
    EXPECT_FALSE(false_value.extract());
}

TEST(TValue, CheckedBoolConstructionNamesTargetTypeOnFailure)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<TValue<Bool>> boolean =
        TValue<Bool>::from_value_checked(context.thread(), Value::None());

    EXPECT_TRUE(boolean.has_exception());
    EXPECT_TRUE(boolean.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"invalid typed value construction for bool");
}

TEST(TValue, CheckedExceptionConstructionAcceptsExceptionObjects)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<ClassObject> base_exception = TValue<ClassObject>::from_oop(
        context.vm().class_for_native_layout(NativeLayoutId::Exception));
    TValue<Exception> exception = make_exception_object_with_string(
        active_thread(), base_exception, L"boom");

    Expected<TValue<Exception>> checked = TValue<Exception>::from_value_checked(
        context.thread(), exception.raw_value());

    ASSERT_TRUE(checked.has_value());
    EXPECT_EQ(exception.raw_value(), checked.value().raw_value());
    EXPECT_FALSE(context.thread()->has_pending_exception());
}

TEST(TValue, CheckedExceptionConstructionNamesTargetTypeOnFailure)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<TValue<Exception>> exception =
        TValue<Exception>::from_value_checked(context.thread(),
                                              Value::from_smi(42));

    EXPECT_TRUE(exception.has_exception());
    EXPECT_TRUE(exception.raw_value().is_exception_marker());
    expect_pending_exception(
        context.thread(), L"TypeError",
        L"invalid typed value construction for BaseException");
}

TEST(Value, InlineTypePredicatesDistinguishSmiBoolNoneAndSingletons)
{
    EXPECT_TRUE(Value::from_smi(0).is_smi());
    EXPECT_TRUE(Value::from_smi(0).is_integer());
    EXPECT_FALSE(Value::from_smi(0).is_bool());
    EXPECT_FALSE(Value::from_smi(0).is_none());
    EXPECT_FALSE(Value::from_smi(0).is_not_implemented_singleton());
    EXPECT_FALSE(Value::from_smi(0).is_ellipsis_singleton());

    EXPECT_TRUE(Value::True().is_bool());
    EXPECT_TRUE(Value::False().is_bool());
    EXPECT_FALSE(Value::True().is_smi());
    EXPECT_FALSE(Value::False().is_smi());
    EXPECT_FALSE(Value::True().is_none());
    EXPECT_FALSE(Value::False().is_none());
    EXPECT_FALSE(Value::True().is_not_implemented_singleton());
    EXPECT_FALSE(Value::False().is_not_implemented_singleton());
    EXPECT_FALSE(Value::True().is_ellipsis_singleton());
    EXPECT_FALSE(Value::False().is_ellipsis_singleton());

    EXPECT_TRUE(Value::None().is_none());
    EXPECT_FALSE(Value::None().is_smi());
    EXPECT_FALSE(Value::None().is_bool());
    EXPECT_FALSE(Value::None().is_not_implemented_singleton());
    EXPECT_FALSE(Value::None().is_ellipsis_singleton());

    EXPECT_TRUE(Value::NotImplemented().is_not_implemented_singleton());
    EXPECT_FALSE(Value::NotImplemented().is_smi());
    EXPECT_FALSE(Value::NotImplemented().is_bool());
    EXPECT_FALSE(Value::NotImplemented().is_none());
    EXPECT_FALSE(Value::NotImplemented().is_ellipsis_singleton());
    EXPECT_TRUE(Value::NotImplemented().is_truthy());

    EXPECT_TRUE(Value::Ellipsis().is_ellipsis_singleton());
    EXPECT_FALSE(Value::Ellipsis().is_smi());
    EXPECT_FALSE(Value::Ellipsis().is_bool());
    EXPECT_FALSE(Value::Ellipsis().is_none());
    EXPECT_FALSE(Value::Ellipsis().is_not_implemented_singleton());
    EXPECT_TRUE(Value::Ellipsis().is_truthy());
}

TEST(Value, InlineSingletonsHaveDistinctLowTags)
{
    EXPECT_EQ(0u, Value::from_smi(0).as.integer & value_tag_mask);
    EXPECT_EQ(value_boolean_tag, Value::False().as.integer & value_tag_mask);
    EXPECT_EQ(value_boolean_tag, Value::True().as.integer & value_tag_mask);
    EXPECT_NE(Value::None().as.integer & value_tag_mask,
              Value::NotImplemented().as.integer & value_tag_mask);
    EXPECT_NE(Value::None().as.integer & value_tag_mask,
              Value::Ellipsis().as.integer & value_tag_mask);
    EXPECT_NE(Value::NotImplemented().as.integer & value_tag_mask,
              Value::Ellipsis().as.integer & value_tag_mask);
}

TEST(TValue, CustomCheckedConstructionReturnsExpectedSuccess)
{
    test::VmTestContext context;
    Expected<TValue<SMI>> smi =
        TValue<SMI>::from_value_or_raise(context.thread(), Value::from_smi(42),
                                         L"TypeError", L"expected an SMI");

    ASSERT_TRUE(smi.has_value());
    EXPECT_EQ(42, smi.value().extract());
}

TEST(TValue, CustomCheckedConstructionRaisesSuppliedExceptionOnFailure)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<TValue<SMI>> smi = TValue<SMI>::from_value_or_raise(
        context.thread(), Value::None(), L"TypeError", L"expected an SMI");

    EXPECT_TRUE(smi.has_exception());
    EXPECT_TRUE(smi.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"expected an SMI");
}

TEST(TValue, CheckedBorrowUsesTypedValueError)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<> owner(context.thread(), Value::True());
    auto result = Borrowed<TValue<SMI>>::from_value_checked(context.thread(),
                                                            owner.borrow());
    EXPECT_TRUE(result.has_exception());
    EXPECT_EQ(Value::True(), owner.value());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"invalid typed value construction for SMI");
}

TEST(TValue, CheckedBorrowRaisesSuppliedException)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<> owner(context.thread(), Value::None());
    auto result = Borrowed<TValue<SMI>>::from_value_or_raise(
        context.thread(), owner.borrow(), L"ValueError", L"expected an SMI");
    EXPECT_TRUE(result.has_exception());
    EXPECT_EQ(Value::None(), owner.value());
    expect_pending_exception(context.thread(), L"ValueError",
                             L"expected an SMI");
}

TEST(TValue, AssumedConstructionAssertsTypeAndReturnsTypedValue)
{
    TValue<SMI> smi = TValue<SMI>::from_value_assumed(Value::from_smi(42));

    EXPECT_EQ(42, smi.extract());
}

TEST(Expected, TryMacroUnwrapsSuccess)
{
    test::VmTestContext context;
    EXPECT_EQ(Value::from_smi(42),
              require_smi_for_test(context.thread(), Value::from_smi(42)));
}

TEST(Expected, TryMacroPropagatesExceptionMarker)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Value result = require_smi_for_test(context.thread(), Value::None());

    EXPECT_TRUE(result.is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"test expected an SMI");
}

TEST(Expected, TryMacroPropagatesIntoDifferentExpectedPayload)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<TValue<Bool>> result =
        require_smi_then_return_bool_for_test(context.thread(), Value::None());

    EXPECT_TRUE(result.has_exception());
    EXPECT_TRUE(result.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"test expected an SMI");
}

TEST(Expected, TryMacroForwardsFailureWithoutAnActiveThread)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    auto failure = Expected<TValue<SMI>>::raise_exception(
        context.thread(), L"TypeError", L"test expected an SMI");
    auto forward = [](Expected<TValue<SMI>> source) -> Expected<void> {
        (void)CL_TRY(std::move(source));
        return Expected<void>::ok();
    };
    {
        ThreadState::NoActiveThreadScope no_active_thread;
        EXPECT_TRUE(forward(failure).has_exception());
    }
    expect_pending_exception(context.thread(), L"TypeError",
                             L"test expected an SMI");
}

TEST(Expected, TryMacroUnwrapsSuccessInExpectedReturningFunction)
{
    test::VmTestContext context;
    Expected<TValue<Bool>> result = require_smi_then_return_bool_for_test(
        context.thread(), Value::from_smi(42));

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result.value().extract());
}

TEST(Expected, ValueBackedSuccessUsesRawValueRepresentation)
{
    Expected<Value> expected(Value::from_smi(42));

    EXPECT_TRUE(expected.has_value());
    EXPECT_FALSE(expected.has_exception());
    EXPECT_TRUE(expected);
    EXPECT_EQ(Value::from_smi(42), expected.value());
    EXPECT_EQ(Value::from_smi(42), *expected);
    EXPECT_EQ(Value::from_smi(42), expected.raw_value());
}

TEST(Expected, OkConstructorMatchesValueConstructor)
{
    Expected<Value> expected = Expected<Value>::ok(Value::from_smi(42));

    EXPECT_TRUE(expected.has_value());
    EXPECT_EQ(Value::from_smi(42), expected.value());
}

TEST(Expected, ValueBackedExceptionUsesExceptionMarkerNiche)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<Value> expected = Expected<Value>::raise_exception(
        context.thread(), L"TypeError", L"bad value");

    EXPECT_FALSE(expected.has_value());
    EXPECT_TRUE(expected.has_exception());
    EXPECT_FALSE(expected);
    EXPECT_TRUE(expected.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError", L"bad value");
}

TEST(Expected, PropagatedExceptionCarriesExistingExceptionMarker)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    (void)context.thread()->set_pending_builtin_exception_string(
        L"TypeError", L"already pending");

    Expected<Value> expected =
        Expected<Value>::propagate_exception(context.thread());

    EXPECT_TRUE(expected.has_exception());
    EXPECT_TRUE(expected.raw_value().is_exception_marker());
    expect_pending_exception(context.thread(), L"TypeError",
                             L"already pending");
}

TEST(Expected, RecursesSemanticTypeThroughTypedValue)
{
    using ExpectedSmi = Expected<TValue<SMI>>;

    static_assert(std::is_same_v<ExpectedSmi::semantic_type, SMI>);

    ExpectedSmi expected = ExpectedSmi::ok(TValue<SMI>::from_smi(42));

    EXPECT_TRUE(expected.has_value());
    EXPECT_EQ(Value::from_smi(42), expected.raw_value());
    EXPECT_EQ(42, expected.value().extract());
    EXPECT_EQ(42, (*expected).extract());
}

TEST(Expected, NoneTypedValueRepresentsNoneOrException)
{
    using ExpectedNone = Expected<TValue<None>>;

    static_assert(sizeof(ExpectedNone) == sizeof(Value));
    static_assert(std::is_same_v<ExpectedNone::semantic_type, None>);

    ExpectedNone success = ExpectedNone::ok(TValue<None>::None());

    EXPECT_TRUE(success.has_value());
    EXPECT_EQ(Value::None(), success.value().raw_value());
    EXPECT_EQ(Value::None(), success.raw_value());
}

TEST(Expected, NonValueBackedSuccessUsesBoolWord)
{
    Expected<int32_t> expected = Expected<int32_t>::ok(42);

    EXPECT_TRUE(expected.has_value());
    EXPECT_FALSE(expected.has_exception());
    EXPECT_TRUE(expected);
    EXPECT_EQ(42, expected.value());
    EXPECT_EQ(42, *expected);
}

TEST(Expected, NonValueBackedExceptionTracksPendingException)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Expected<int32_t> expected = Expected<int32_t>::raise_exception(
        context.thread(), L"TypeError", L"bad value");

    EXPECT_FALSE(expected.has_value());
    EXPECT_TRUE(expected.has_exception());
    EXPECT_FALSE(expected);
    expect_pending_exception(context.thread(), L"TypeError", L"bad value");
}

TEST(Expected, TryMacroUnwrapsSuccessInNonValueExpectedReturningFunction)
{
    test::VmTestContext context;
    Expected<int32_t> result = require_smi_then_return_int_for_test(
        context.thread(), Value::from_smi(42));

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(42, result.value());
}

TEST(Expected, NonValueBackedSuccessManagesNonTrivialLifetime)
{
    NonTrivialPayload::reset();

    {
        Expected<NonTrivialPayload> expected =
            Expected<NonTrivialPayload>::ok(NonTrivialPayload(7));

        EXPECT_TRUE(expected.has_value());
        EXPECT_EQ(7, expected.value().value);
        EXPECT_EQ(1, NonTrivialPayload::live);
    }

    EXPECT_EQ(0, NonTrivialPayload::live);
}

TEST(Expected, NonValueBackedExceptionDoesNotConstructPayload)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    NonTrivialPayload::reset();

    {
        Expected<NonTrivialPayload> expected =
            Expected<NonTrivialPayload>::raise_exception(
                context.thread(), L"TypeError", L"bad value");

        EXPECT_TRUE(expected.has_exception());
        EXPECT_EQ(0, NonTrivialPayload::live);
    }

    EXPECT_EQ(0, NonTrivialPayload::live);
}

TEST(Expected, NonValueBackedCopyAndMoveManageNonTrivialLifetime)
{
    NonTrivialPayload::reset();

    {
        Expected<NonTrivialPayload> original =
            Expected<NonTrivialPayload>::ok(NonTrivialPayload(7));
        Expected<NonTrivialPayload> copied = original;
        Expected<NonTrivialPayload> moved = std::move(copied);

        EXPECT_EQ(3, NonTrivialPayload::live);
        EXPECT_EQ(7, original.value().value);
        EXPECT_EQ(7, moved.value().value);
        EXPECT_GE(NonTrivialPayload::copies, 1);
        EXPECT_GE(NonTrivialPayload::moves, 1);
    }

    EXPECT_EQ(0, NonTrivialPayload::live);
}

TEST(Optional, ValueBackedNoneUsesNoneNiche)
{
    Optional<Value> optional = Optional<Value>::none();

    EXPECT_FALSE(optional.has_value());
    EXPECT_TRUE(optional.is_none());
    EXPECT_FALSE(optional);
    EXPECT_EQ(Value::None(), optional.raw_value());
}

TEST(Optional, ConstructsSomeValueAndUnpacksLikeStdOptional)
{
    Optional<Value> optional(Value::from_smi(42));

    EXPECT_TRUE(optional.has_value());
    EXPECT_FALSE(optional.is_none());
    EXPECT_TRUE(optional);
    EXPECT_EQ(Value::from_smi(42), optional.value());
    EXPECT_EQ(Value::from_smi(42), *optional);
    EXPECT_EQ(Value::from_smi(42), optional.raw_value());
}

TEST(Optional, TypedValueUnpacksThroughFromValueUnchecked)
{
    Optional<TValue<SMI>> optional(TValue<SMI>::from_smi(42));

    EXPECT_TRUE(optional.has_value());
    EXPECT_EQ(Value::from_smi(42), optional.raw_value());
    EXPECT_EQ(42, optional.value().extract());
    EXPECT_EQ(42, (*optional).extract());
}

TEST(Optional, RecursesSemanticTypeThroughExpectedAndTypedValue)
{
    using MaybeString = Optional<Expected<TValue<String>>>;

    static_assert(std::is_same_v<MaybeString::semantic_type, String>);
}
