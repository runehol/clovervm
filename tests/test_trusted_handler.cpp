#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "runtime/native_stack.h"
#include "runtime/trusted_handler.h"
#include "runtime/virtual_machine.h"
#include "test_helpers.h"
#include "util/fixed_wide_string.h"

#include <gtest/gtest.h>

using namespace cl;

namespace
{
    template <FixedWideString String> struct FixedWideStringProbe
    {
        static constexpr auto value = String;
    };

    static_assert(FixedWideStringProbe<L"dunder method">::value.size() == 13);
    static_assert(FixedWideStringProbe<L"dunder method">::value.c_str()[6] ==
                  L' ');

    Value test_binary_handler(ThreadState *, Value, Value)
    {
        return Value::None();
    }

    using TestHandler =
        TrustedHandlerDefinition<test_binary_handler,
                                 TrustedHandlerEffects::Allocate |
                                     TrustedHandlerEffects::MayRaise,
                                 TrustedHandlerSemantics::Add>;
}  // namespace

static_assert(sizeof(TrustedHandlerMetadata) == 4);
static_assert(sizeof(TrustedResolution) == 16);
static_assert(sizeof(OperatorInlineCache) == 72);

TEST(TrustedHandler, CacheCarriesResolutionMetadataUntilCleared)
{
    auto cache = OperatorInlineCache::trusted_handler_call(
        ShapeKey::from_value(Value::from_smi(1)),
        ShapeKey::from_value(Value::from_smi(2)), TestHandler::resolution(),
        nullptr, nullptr);
    EXPECT_EQ(test_binary_handler, cache.trusted_handler.binary);
    EXPECT_EQ(TrustedHandlerArity::Binary,
              cache.trusted_handler_metadata.arity);
    EXPECT_EQ(TestHandler::effects, cache.trusted_handler_metadata.effects);
    EXPECT_EQ(TestHandler::semantics, cache.trusted_handler_metadata.semantics);
    cache.clear();
    EXPECT_TRUE(cache.trusted_handler.is_null());
    EXPECT_EQ(TrustedHandlerMetadata{}, cache.trusted_handler_metadata);
}

TEST(TrustedHandler, DefinitionRegistersMetadata)
{
    VirtualMachine vm;

    TestHandler::register_with(vm);
    TestHandler::register_with(vm);

    std::optional<TrustedHandlerMetadata> metadata =
        vm.trusted_handler_metadata(
            erase_trusted_handler_target(test_binary_handler));
    ASSERT_TRUE(metadata.has_value());
    EXPECT_EQ(TrustedHandlerArity::Binary, metadata->arity);
    EXPECT_EQ(TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise,
              metadata->effects);
    EXPECT_EQ(TrustedHandlerSemantics::Add, metadata->semantics);

    TrustedResolution resolution = TestHandler::resolution();
    EXPECT_EQ(TrustedResolutionKind::TrustedHandler, resolution.kind());
    EXPECT_EQ(TrustedHandlerArity::Binary, resolution.metadata().arity);
    EXPECT_EQ(test_binary_handler, resolution.binary());
}

TEST(TrustedHandler, CallPythonImpliesAllocationMutationAndSafepoints)
{
    VirtualMachine vm;
    constexpr TrustedHandlerEffects effects =
        TrustedHandlerEffects::CallPython | TrustedHandlerEffects::Allocate |
        TrustedHandlerEffects::MutateExistingObjects |
        TrustedHandlerEffects::MayEnterSafepoint;
    vm.register_trusted_handler(test_binary_handler,
                                TrustedHandlerEffects::CallPython);
    vm.register_trusted_handler(test_binary_handler, effects);

    auto metadata = vm.trusted_handler_metadata(
        erase_trusted_handler_target(test_binary_handler));
    ASSERT_TRUE(metadata.has_value());
    EXPECT_EQ(effects, metadata->effects);
}

TEST(TrustedHandlerDeathTest, ConflictingRegistrationIsFatal)
{
    EXPECT_DEATH(
        {
            VirtualMachine vm;
            vm.register_trusted_handler(test_binary_handler,
                                        TrustedHandlerEffects::None,
                                        TrustedHandlerSemantics::Add);
            vm.register_trusted_handler(test_binary_handler,
                                        TrustedHandlerEffects::MayRaise,
                                        TrustedHandlerSemantics::Add);
        },
        "conflicting trusted handler registration");
}

namespace
{
    Value reenter_setitem(ThreadState *thread, Value self, Value key,
                          Value value)
    {
        StackRoot<Value> owner(thread, self);
        StackRoot<Value> index(thread, key);
        StackRoot<Value> replacement(thread, value);
        return thread->call_clovervm_method(
            owner.value(),
            thread->get_machine()->get_or_create_interned_string_value(
                L"apply"),
            index.value(), replacement.value());
    }

    Value reenter_enter(ThreadState *thread, Value self)
    {
        return reenter_setitem(thread, self, Value::from_smi(0),
                               Value::from_smi(7));
    }

    TrustedResolution resolve_reenter_setitem(VirtualMachine *, ShapeKey,
                                              ShapeKey,
                                              TrustedHandlerOperandOrder order,
                                              TrustedHandlerArity arity)
    {
        if(order == TrustedHandlerOperandOrder::Normal &&
           arity == TrustedHandlerArity::Ternary)
            return TrustedHandlerDefinition<
                reenter_setitem,
                TrustedHandlerEffects::CallPython |
                    TrustedHandlerEffects::MayRaise>::resolution();
        if(order == TrustedHandlerOperandOrder::Normal &&
           arity == TrustedHandlerArity::Unary)
            return TrustedHandlerDefinition<
                reenter_enter,
                TrustedHandlerEffects::CallPython |
                    TrustedHandlerEffects::MayRaise>::resolution();
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }
}  // namespace

TEST(TrustedHandler,
     TernaryAndSpecialMethodReplayPreserveCallerAcrossManagedReentry)
{
    for(bool direct_method: {false, true})
    {
        SCOPED_TRACE(direct_method);
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        StackRoot<TValue<ClassObject>> cls(
            thread,
            TValue<ClassObject>::from_value_assumed(context.run_file(
                L"class Target:\n"
                L"    def __setitem__(self, key, value):\n"
                L"        raise AssertionError('trusted handler was skipped')\n"
                L"    def __enter__(self):\n"
                L"        raise AssertionError('trusted enter handler was "
                L"skipped')\n"
                L"    def __exit__(self, kind, value, tb):\n"
                L"        pass\n"
                L"    def apply(self, key, value):\n"
                L"        scratch = [value, key, value]\n"
                L"        self.result = scratch[0]\n"
                L"Target\n")));
        auto method = cls.extract()->get_own_property(
            context.vm().get_or_create_interned_string_value(
                direct_method ? L"__enter__" : L"__setitem__"));
        ASSERT_TRUE(has_native_layout<Function>(method));
        method.get_ptr<Function>()
            ->code_object.extract()
            ->trusted_handler_resolver = resolve_reenter_setitem;
        context.vm().register_trusted_handler(
            reenter_setitem, TrustedHandlerEffects::Allocate |
                                 TrustedHandlerEffects::MayEnterSafepoint |
                                 TrustedHandlerEffects::MayRaise |
                                 TrustedHandlerEffects::CallPython);
        context.vm().register_trusted_handler(
            reenter_enter, TrustedHandlerEffects::Allocate |
                               TrustedHandlerEffects::MayEnterSafepoint |
                               TrustedHandlerEffects::MayRaise |
                               TrustedHandlerEffects::CallPython);
        StackRoot<Value> receiver(thread, Value::None());
        // Construct through Python to exercise the normal class call boundary.
        StackRoot<TValue<Function>> factory(
            thread, TValue<Function>::from_value_assumed(context.run_file(
                        L"def make(cls):\n    return cls()\nmake\n")));
        receiver =
            thread->call_clovervm_function(factory.value(), cls.raw_value());
        ASSERT_FALSE(receiver.value().is_exception_marker());
        const wchar_t *source = direct_method ? LR"(
def exercise(target):
    saved = [10, 20, 30]
    for n in range(3):
        with target:
            assert saved == [10, 20, 30]
            assert target.result == 7
exercise
)"
                                              : LR"(
def exercise(target):
    saved = [10, 20, 30]
    for n in range(3):
        target[0] = n
        assert saved == [10, 20, 30]
        assert target.result == n
exercise
)";
        StackRoot<TValue<Function>> exercise(
            thread,
            TValue<Function>::from_value_assumed(context.run_file(source)));
        context.vm().start_forcing_safepoints(
            cl::SafepointAction::ExplicitFullCollection);
        Value result =
            thread->call_clovervm_function(exercise.value(), receiver.value());
        if(result.is_exception_marker())
        {
            ADD_FAILURE() << string_as_wchar_t(test::native_exception_message(
                thread->pending_exception_object()));
            return;
        }
        ASSERT_EQ(Value::None(), result);
        ASSERT_EQ(Value::None(), thread->call_clovervm_function(
                                     exercise.value(), receiver.value()));
    }
}

namespace
{
    Value check_published_caller(ThreadState *thread, Value)
    {
        Value code = Value::not_present();
        NativeStackWalk::from_native_safepoint().visit_frames(
            [&](Value *fp, const char *site, const Value *, const Value *) {
                if(classify_frame(site) != StaticFrameKind::Interpreter)
                    return;
                if(code.is_not_present())
                    code = fp[FrameHeaderCodeObjectOffset];
            });
        if(!has_native_layout<CodeObject>(code))
        {
            ADD_FAILURE() << "Missing caller frame";
            return Value::True();
        }
        EXPECT_STREQ(
            L"exercise",
            string_as_wchar_t(code.get_ptr<CodeObject>()->name.value()));
        return Value::True();
    }

    Value check_published_binary_caller(ThreadState *thread, Value self, Value)
    {
        return check_published_caller(thread, self);
    }

    TrustedResolution resolve_caller_probe(VirtualMachine *, ShapeKey, ShapeKey,
                                           TrustedHandlerOperandOrder,
                                           TrustedHandlerArity arity)
    {
        if(arity == TrustedHandlerArity::Unary)
            return TrustedHandlerDefinition<
                check_published_caller,
                TrustedHandlerEffects::MayEnterSafepoint>::resolution();
        if(arity == TrustedHandlerArity::Binary)
            return TrustedHandlerDefinition<
                check_published_binary_caller,
                TrustedHandlerEffects::MayEnterSafepoint>::resolution();
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }
}  // namespace

TEST(TrustedHandler, OperatorWalkAndReplayPublishTheActiveCaller)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<Value> receiver(thread, context.run_file(LR"(
class Target:
    def __neg__(self): raise AssertionError
    def __bool__(self): raise AssertionError
    def __getitem__(self, key): raise AssertionError
    def __delitem__(self, key): raise AssertionError
    def __contains__(self, key): raise AssertionError
Target()
)"));
    ASSERT_FALSE(receiver.value().is_exception_marker());
    context.vm().register_trusted_handler(check_published_caller,
                                          TrustedHandlerEffects::CallPython);
    context.vm().register_trusted_handler(check_published_binary_caller,
                                          TrustedHandlerEffects::CallPython);
    for(auto name: {L"__neg__", L"__bool__", L"__getitem__", L"__delitem__",
                    L"__contains__"})
    {
        auto key = context.vm().get_or_create_interned_string_value(name);
        Value method =
            thread->class_of_value(receiver.value())->get_own_property(key);
        ASSERT_TRUE(has_native_layout<Function>(method));
        method.get_ptr<Function>()
            ->code_object.extract()
            ->trusted_handler_resolver = resolve_caller_probe;
    }

    // Separate native entries prevent a preceding operator from having
    // already published the right frame on either the cold or warm call.
    for(auto source: {L"def exercise(x): return -x\nexercise",
                      L"def exercise(x): return not x\nexercise",
                      L"def exercise(x): return x[0]\nexercise",
                      L"def exercise(x): del x[0]\nexercise",
                      L"def exercise(x): return 0 in x\nexercise"})
    {
        SCOPED_TRACE(source);
        Value function = context.run_file(source);
        ASSERT_TRUE(has_native_layout<Function>(function));
        StackRoot<TValue<Function>> exercise(
            thread, TValue<Function>::from_value_assumed(function));
        for(int i = 0; i < 2; ++i)
        {
            SCOPED_TRACE(i);
            ASSERT_FALSE(
                thread
                    ->call_clovervm_function(exercise.value(), receiver.value())
                    .is_exception_marker());
            const auto &caches = exercise.extract()
                                     ->code_object.extract()
                                     ->inline_caches.operator_caches;
            ASSERT_FALSE(caches.empty());
            ASSERT_FALSE(caches[0].trusted_handler.is_null());
        }
    }
}

namespace
{
    Value relocating_truth(ThreadState *thread, Value self)
    {
        StackRoot<Value> receiver(thread, self);
        auto name = thread->get_machine()->get_or_create_interned_string_value(
            L"collect_and_test");
        const auto before = receiver.value().as.integer;
        Value result = thread->call_clovervm_method(receiver.value(), name);
        EXPECT_NE(before, receiver.value().as.integer);
        return result;
    }

    TrustedResolution resolve_relocating_truth(VirtualMachine *, ShapeKey,
                                               ShapeKey,
                                               TrustedHandlerOperandOrder,
                                               TrustedHandlerArity arity)
    {
        if(arity == TrustedHandlerArity::Unary)
            return TrustedHandlerDefinition<
                relocating_truth,
                TrustedHandlerEffects::CallPython |
                    TrustedHandlerEffects::MayRaise>::resolution();
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }
}  // namespace

TEST(TrustedHandler, ConditionalJumpsReloadRelocatedReceiver)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    StackRoot<Value> receiver(thread, context.run_file(LR"(
import gc
class Target:
    def __bool__(self): raise AssertionError
    def collect_and_test(self):
        gc.collect()
        return self.truth
Target()
)"));
    ASSERT_FALSE(receiver.value().is_exception_marker());
    auto key = context.vm().get_or_create_interned_string_value(L"__bool__");
    Value method =
        thread->class_of_value(receiver.value())->get_own_property(key);
    ASSERT_TRUE(has_native_layout<Function>(method));
    method.get_ptr<Function>()
        ->code_object.extract()
        ->trusted_handler_resolver = resolve_relocating_truth;
    context.vm().register_trusted_handler(
        relocating_truth, TrustedHandlerEffects::Allocate |
                              TrustedHandlerEffects::MayEnterSafepoint |
                              TrustedHandlerEffects::MayRaise |
                              TrustedHandlerEffects::CallPython);

    StackRoot<TValue<Function>> exercise(
        thread, TValue<Function>::from_value_assumed(context.run_file(LR"(
def exercise(x):
    x.truth = True
    first = (x or None) is x
    x.truth = False
    second = (x and None) is x
    return first and second
exercise
)")));
    for(int i = 0; i < 2; ++i)
    {
        SCOPED_TRACE(i);
        EXPECT_EQ(Value::True(), thread->call_clovervm_function(
                                     exercise.value(), receiver.value()));
    }
}
