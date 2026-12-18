#include "builtin_types/str.h"
#include "compiler/scope.h"
#include "object_model/member.h"
#include "object_model/typed_value.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"
#include <gtest/gtest.h>
#include <type_traits>

using namespace cl;

namespace
{
    Value raw_value_from_typed_string(TValue<String> value)
    {
        return value.raw_value();
    }

    Value raw_value_from_value(Value value) { return value.raw_value(); }

    static_assert(std::is_trivially_destructible_v<Member<Value>>);
    static_assert(std::is_trivially_destructible_v<MemberHeapPtr<Scope>>);
}  // namespace

TEST(HeapPtr, ScopeUsesDirectHeapPointerHandle)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    Scope *scope =
        context.thread()->make_internal_raw<Scope>(context.thread(), nullptr);

    HeapPtr<Scope> scope_ptr(scope);

    EXPECT_EQ(scope, scope_ptr.get());
    EXPECT_TRUE(scope_ptr.get()->empty());
}

TEST(Member, CopiesAndAssignmentsUseIndependentSlots)
{
    Member<Value> first(Value::from_smi(1));
    Member<Value> copy(first);
    Member<Value> member(first);
    first = Value::from_smi(2);
    EXPECT_EQ(Value::from_smi(1), copy.value());
    EXPECT_EQ(Value::from_smi(1), member.value());
    member = first;
    copy = member;
    EXPECT_EQ(Value::from_smi(2), copy.value());
}

TEST(HeapPtr, WrappedPointersCopyAndClearIndependently)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    Scope *scope =
        context.thread()->make_internal_raw<Scope>(context.thread(), nullptr);
    HeapPtr<Scope> pointer(scope);
    MemberHeapPtr<Scope> member;
    member = pointer;
    auto copy = member;
    member = nullptr;
    EXPECT_EQ(nullptr, member.get());
    EXPECT_EQ(scope, copy.get());
}

TEST(Member, StoresTypedWrapper)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *string = context.thread()->make_internal_raw<String>(L"member2");
    TValue<String> typed_string = TValue<String>::from_oop(string);

    static_assert(
        std::is_same_v<Member<TValue<String>>::semantic_type, String>);
    static_assert(sizeof(Member<TValue<String>>) == sizeof(TValue<String>));

    Member<TValue<String>> member(typed_string);

    EXPECT_EQ(typed_string.raw_value(), member.raw_value());
    EXPECT_EQ(string, member.value().extract());
    EXPECT_EQ(string, (*member).extract());
}

TEST(Member, StoresRawValue)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *string = context.thread()->make_internal_raw<String>(L"member2");
    Value value = Value::from_oop(string);

    static_assert(std::is_same_v<Member<Value>::semantic_type, Value>);
    static_assert(sizeof(Member<Value>) == sizeof(Value));
    static_assert(!std::is_default_constructible_v<Member<Value>>);
    static_assert(!std::is_default_constructible_v<Member<TValue<String>>>);
    static_assert(
        std::is_default_constructible_v<Member<Optional<TValue<String>>>>);

    Member<Value> member(value);

    EXPECT_EQ(value, member.raw_value());
    EXPECT_EQ(value, member.value());
    EXPECT_EQ(value, raw_value_from_value(member));
}

TEST(Member, DefaultConstructsWhenWrappedTypeHasDefault)
{
    Member<Optional<TValue<String>>> member;

    EXPECT_FALSE(member.value().has_value());
    EXPECT_EQ(Value::None(), member.raw_value());
}

TEST(Member, ConvertsToWrappedType)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *string = context.thread()->make_internal_raw<String>(L"member2");
    TValue<String> typed_string = TValue<String>::from_oop(string);
    Member<TValue<String>> member(typed_string);

    EXPECT_EQ(typed_string.raw_value(), raw_value_from_typed_string(member));
}

TEST(Member, ComparesByRawValue)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *first = context.thread()->make_internal_raw<String>(L"first");
    String *second = context.thread()->make_internal_raw<String>(L"second");

    Member<TValue<String>> member_first(TValue<String>::from_oop(first));
    Member<TValue<String>> member_first_again(TValue<String>::from_oop(first));
    Member<TValue<String>> member_second(TValue<String>::from_oop(second));

    EXPECT_EQ(member_first, member_first_again);
    EXPECT_NE(member_first, member_second);
}

TEST(Member, AssignmentReplacesAndClearsOptionalValue)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());

    String *first = context.thread()->make_internal_raw<String>(L"first");
    String *second = context.thread()->make_internal_raw<String>(L"second");
    using MaybeString = Optional<TValue<String>>;

    Member<MaybeString> member(
        MaybeString::some(TValue<String>::from_oop(first)));

    EXPECT_EQ(first, member.value().value().extract());
    member = MaybeString::some(TValue<String>::from_oop(second));
    EXPECT_EQ(second, member.value().value().extract());

    member = MaybeString::none();
    EXPECT_TRUE(member.raw_value().is_none());
}
