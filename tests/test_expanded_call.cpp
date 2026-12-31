#include "memory/root.h"
#include "runtime/expanded_call.h"

#include "builtin_types/dict.h"
#include "builtin_types/tuple.h"
#include "bytecode/bytecode_decoder.h"
#include "bytecode/code_object_builder.h"
#include "bytecode/code_object_print.h"
#include "import_system/module_global.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "runtime/call_adaptation.h"
#include "runtime/exception_object.h"
#include "runtime/thread_state.h"
#include "test_helpers.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace cl;

namespace
{
    class ExpandedCallBinding : public testing::Test
    {
    protected:
        void load(const wchar_t *source)
        {
            inputs = context.run_file(source);
            ASSERT_FALSE(inputs.value().is_exception_marker());
            ASSERT_TRUE(has_native_layout<Tuple>(inputs.value()));
        }

        Value input(size_t idx) const
        {
            return inputs.value().get_ptr<Tuple>()->item_unchecked(idx);
        }

        TValue<Function> function() const
        {
            return TValue<Function>::from_value_assumed(input(0));
        }

        TValue<Dict> keywords() const
        {
            return TValue<Dict>::from_value_assumed(input(1));
        }

        Expected<ExpandedCallBindingPlan> build(uint32_t positional_count)
        {
            return build_expanded_call_binding_plan(
                context.thread(), function(), positional_count, keywords());
        }

        void expect_type_error(const Expected<ExpandedCallBindingPlan> &result,
                               const wchar_t *message)
        {
            ASSERT_TRUE(result.has_exception());
            TValue<Exception> exception =
                context.thread()->pending_exception_object();
            EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
                      exception.extract()->get_shape()->get_class());
            EXPECT_EQ(
                std::wstring(message),
                string_as_wchar_t(test::native_exception_message(exception)));
        }

        test::VmTestContext context;
        ThreadState::ActivationScope activation{context.thread()};
        RegisteredRoot<> inputs{context.thread(), Value::None()};
    };
}  // namespace

TEST_F(ExpandedCallBinding, RecordsLogicalDestinationsDefaultsAndLeftovers)
{
    load(LR"(
def f(a, b=2, *args, c, d=4, **rest): pass
(f, {'c': 3, 'extra': 5, 'b': 6})
)");
    auto result = build(1);
    ASSERT_FALSE(result.has_exception());
    EXPECT_EQ((std::vector<int32_t>{3, UnmatchedKeyword, 1}),
              result.value().keyword_destinations);
    EXPECT_EQ((std::vector<uint32_t>{4}), result.value().default_slots);
    EXPECT_EQ(KwargsAction::BuildLeftovers, result.value().kwargs_action);
    EXPECT_EQ(3u, keywords().extract()->size());
}

TEST_F(ExpandedCallBinding, AppliesPlanToVectorWithoutFrameHeader)
{
    load(LR"(
def f(a, b=2, *, c): pass
(f, {'c': 3}, (1,))
)");
    auto plan = build(1);
    ASSERT_FALSE(plan.has_exception());
    Value output[] = {Value::None(), Value::None(), Value::None(),
                      Value::None(), Value::None()};
    apply_expanded_call_binding_plan(
        context.thread(), function(),
        {TValue<Tuple>::from_value_assumed(input(2))}, keywords(), plan.value(),
        output);
    EXPECT_EQ(Value::from_smi(1), output[0]);
    EXPECT_EQ(Value::from_smi(2), output[1]);
    EXPECT_EQ(Value::from_smi(3), output[2]);
    EXPECT_EQ(Value::None(), output[3]);
    EXPECT_EQ(Value::None(), output[4]);
}

TEST_F(ExpandedCallBinding, LargeSignaturesTrackDefaultsAndDuplicateKeywords)
{
    load(LR"(
def f(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q=17, r=18): pass
(f, {'r': 19})
)");
    auto result = build(16);
    ASSERT_FALSE(result.has_exception());
    EXPECT_EQ((std::vector<int32_t>{17}), result.value().keyword_destinations);
    EXPECT_EQ((std::vector<uint32_t>{16}), result.value().default_slots);

    expect_type_error(build(18), L"invalid keyword argument");
}

TEST_F(ExpandedCallBinding, CachedPlanGuardsCountsOrderAndExactStringContents)
{
    load(LR"(
def f(a=1, b=2): return a + b
(f, {'a': 3, 'b': 4})
)");
    auto result = build(0);
    ASSERT_FALSE(result.has_exception());
    auto cached = make_expanded_call_cache_entry(context.thread(), 0,
                                                 keywords(), result.value());
    ASSERT_NE(nullptr, cached);
    EXPECT_TRUE(expanded_call_cached_plan_matches(context.thread(), *cached, 0,
                                                  keywords()));
    EXPECT_FALSE(expanded_call_cached_plan_matches(context.thread(), *cached, 1,
                                                   keywords()));
    // Releasing the original inputs must not release the cached names.
    load(LR"(
def f(a=1, b=2): return a + b
# Slicing produces equal names without relying on interning or key identity.
(f, {'xa'[1:]: 8, 'xb'[1:]: 9})
)");
    EXPECT_TRUE(expanded_call_cached_plan_matches(context.thread(), *cached, 0,
                                                  keywords()));
    load(LR"(
def f(a=1, b=2): return a + b
(f, {'b': 4, 'a': 3})
)");
    EXPECT_FALSE(expanded_call_cached_plan_matches(context.thread(), *cached, 0,
                                                   keywords()));
    load(LR"(
def f(a=1, b=2): return a + b
(f, {'a': 3})
)");
    EXPECT_FALSE(expanded_call_cached_plan_matches(context.thread(), *cached, 0,
                                                   keywords()));
}

TEST_F(ExpandedCallBinding, ReusesTransportWhenNoKeywordsMatch)
{
    load(LR"(
def f(a=1, **rest): pass
(f, {'extra': 5})
)");
    auto result = build(0);
    ASSERT_FALSE(result.has_exception());
    EXPECT_EQ((std::vector<int32_t>{UnmatchedKeyword}),
              result.value().keyword_destinations);
    EXPECT_EQ((std::vector<uint32_t>{0}), result.value().default_slots);
    EXPECT_EQ(KwargsAction::ReuseTransport, result.value().kwargs_action);
    result = build(1);
    ASSERT_FALSE(result.has_exception());
    EXPECT_TRUE(result.value().default_slots.empty());
    EXPECT_EQ(KwargsAction::ReuseTransport, result.value().kwargs_action);
}

TEST_F(ExpandedCallBinding, PureCollectorsAcceptEmptyTransportAndExtraPositions)
{
    load(LR"(
def f(*args, **rest): pass
(f, {})
)");
    auto result = build(1000);
    ASSERT_FALSE(result.has_exception());
    EXPECT_TRUE(result.value().keyword_destinations.empty());
    EXPECT_TRUE(result.value().default_slots.empty());
    EXPECT_EQ(KwargsAction::ReuseTransport, result.value().kwargs_action);
}

TEST_F(ExpandedCallBinding, AllMatchedKeywordsStillRequireFreshLeftovers)
{
    load(LR"(
def f(a, **rest): pass
(f, {'a': 5})
)");
    auto result = build(0);
    ASSERT_FALSE(result.has_exception());
    EXPECT_EQ((std::vector<int32_t>{0}), result.value().keyword_destinations);
    EXPECT_EQ(KwargsAction::BuildLeftovers, result.value().kwargs_action);
}

TEST_F(ExpandedCallBinding, PositionalOnlyNamesAreUnmatched)
{
    load(LR"(
def f(a, /, **rest): pass
(f, {'a': 5})
)");
    auto result = build(1);
    ASSERT_FALSE(result.has_exception());
    EXPECT_EQ((std::vector<int32_t>{UnmatchedKeyword}),
              result.value().keyword_destinations);
    EXPECT_EQ(KwargsAction::ReuseTransport, result.value().kwargs_action);
}

TEST_F(ExpandedCallBinding, PositionalOnlyNameWithoutCollectorIsRejected)
{
    load(LR"(
def f(a, /): pass
(f, {'a': 5})
)");
    expect_type_error(build(1), L"invalid keyword argument");
}

TEST_F(ExpandedCallBinding, NoCollectorAndSparseDefaults)
{
    load(LR"(
def f(a=1, *, b, c=3): pass
(f, {'b': 5})
)");
    auto result = build(0);
    ASSERT_FALSE(result.has_exception());
    EXPECT_EQ((std::vector<int32_t>{1}), result.value().keyword_destinations);
    EXPECT_EQ((std::vector<uint32_t>{0, 2}), result.value().default_slots);
    EXPECT_EQ(KwargsAction::None, result.value().kwargs_action);
}

TEST_F(ExpandedCallBinding, TraversesStringKeyedStorageAndSkipsDeletedEntries)
{
    load(LR"(
def f(a, b): pass
d = {'removed': 0, 'b': 2, 'a': 1}
del d['removed']
(f, d)
)");
    ASSERT_EQ(context.thread()->get_exact_dict_string_key_shape(),
              keywords().extract()->get_shape());
    auto result = build(0);
    ASSERT_FALSE(result.has_exception());
    EXPECT_EQ((std::vector<int32_t>{1, 0}),
              result.value().keyword_destinations);
}

TEST_F(ExpandedCallBinding,
       ExactNamesNeedNotBeInternedAndFailuresLeaveTransportIntact)
{
    load(LR"(
def f(a): pass
(f, {})
)");
    StackRoot<TValue<String>> key(
        context.thread(), context.thread()->make_object_value<String>(L"a"));
    keywords().extract()->string_keyed_insert(context.thread(), key.value(),
                                              Value::from_smi(5));
    auto success = build(0);
    ASSERT_FALSE(success.has_exception());
    EXPECT_EQ((std::vector<int32_t>{0}), success.value().keyword_destinations);
    expect_type_error(build(1), L"invalid keyword argument");
    context.thread()->clear_pending_exception();
    EXPECT_EQ(1u, keywords().extract()->size());
    Dict::EntryView entry;
    ASSERT_TRUE(keywords().extract()->entry_at(0, entry));
    EXPECT_EQ(key.raw_value(), entry.key);
    EXPECT_EQ(Value::from_smi(5), entry.value);
    auto rebuilt = build(0);
    ASSERT_FALSE(rebuilt.has_exception());
    EXPECT_EQ(success.value().keyword_destinations,
              rebuilt.value().keyword_destinations);
}

TEST_F(ExpandedCallBinding, KeywordErrorsPrecedeExcessAndMissingPositions)
{
    load(LR"(
def f(a, *, required): pass
(f, {'a': 5})
)");
    expect_type_error(build(2), L"invalid keyword argument");
    context.thread()->clear_pending_exception();
    keywords().extract()->clear();
    expect_type_error(build(2), L"wrong number of arguments");
    context.thread()->clear_pending_exception();
    expect_type_error(build(0), L"wrong number of arguments");
}

namespace
{
    class ExpandedCallExecution : public testing::Test
    {
    protected:
        void SetUp() override
        {
            auto name = context.vm().get_or_create_interned_string_value(
                L"<expanded-test>");
            Scope *scope = context.vm().make_immortal_internal_raw<Scope>(
                context.thread(), nullptr);
            CodeObjectBuilder code(&context.vm(), nullptr,
                                   context.vm().global_builtins_module(), scope,
                                   name);
            code.configure_positional_function(3);
            {
                CodeObjectBuilder::TemporaryReg containers(code, 2);
                code.emit_mov(0, containers[0], parameter_register(1)).value();
                code.emit_mov(0, containers[1], parameter_register(2)).value();
                ASSERT_TRUE(code.emit_call_expanded(0, parameter_register(0),
                                                    containers[0]));
            }
            ASSERT_TRUE(code.emit_return(0));
            auto function = code.finalize_immortal_function(&context.vm());
            ASSERT_FALSE(function.has_exception());
            caller_root = Optional<TValue<Function>>::some(function.value());
        }

        void load(const wchar_t *source)
        {
            inputs = context.run_file(source);
            ASSERT_FALSE(inputs.value().is_exception_marker());
            ASSERT_TRUE(has_native_layout<Tuple>(inputs.value()));
        }

        Value input(size_t idx) const
        {
            return inputs.value().get_ptr<Tuple>()->item_unchecked(idx);
        }

        TValue<Function> caller() const { return caller_root.value().value(); }

        Value call()
        {
            return context.thread()->call_clovervm_function(caller(), input(0),
                                                            input(1), input(2));
        }

        ExpandedCallInlineCache &cache()
        {
            return caller()
                .extract()
                ->code_object.extract()
                ->inline_caches.expanded_call_caches[0];
        }

        void check()
        {
            StackRoot<Value> result(context.thread(), call());
            ASSERT_FALSE(result.value().is_exception_marker());
            EXPECT_EQ(Value::True(),
                      context.thread()->call_clovervm_function(
                          TValue<Function>::from_value_assumed(input(3)),
                          result.value()));
        }

        void install_expanded_binding(TValue<Function> function)
        {
            ASSERT_TRUE(store_module_global(
                context.thread(),
                function.extract()
                    ->code_object.extract()
                    ->get_defining_module()
                    .extract(),
                context.vm().get_or_create_interned_string_value(L"expanded"),
                caller().raw_value()));
        }

        test::VmTestContext context;
        ThreadState::ActivationScope activation{context.thread()};
        RegisteredRoot<Optional<TValue<Function>>> caller_root{
            context.thread()};
        RegisteredRoot<> inputs{context.thread(), Value::None()};
    };
    class ExpandedMethodCallExecution : public ExpandedCallExecution
    {
    protected:
        void SetUp() override
        {
            auto name = context.vm().get_or_create_interned_string_value(
                L"<expanded-method-test>");
            Scope *scope = context.vm().make_immortal_internal_raw<Scope>(
                context.thread(), nullptr);
            CodeObjectBuilder code(&context.vm(), nullptr,
                                   context.vm().global_builtins_module(), scope,
                                   name);
            code.configure_positional_function(3);
            uint32_t method =
                code.allocate_constant(
                        interned_string(context.thread(), L"method"))
                    .value();
            {
                CodeObjectBuilder::TemporaryReg pair(code, 2);
                pair_reg = pair[0];
                ASSERT_TRUE(code.emit_load_method(0, parameter_register(0),
                                                  method, pair[0]));
                CodeObjectBuilder::TemporaryReg containers(code, 2);
                code.emit_mov(0, containers[0], parameter_register(1)).value();
                code.emit_mov(0, containers[1], parameter_register(2)).value();
                auto emitted =
                    code.emit_call_method_expanded(0, pair[0], containers[0]);
                ASSERT_FALSE(emitted.has_exception());
                call_pc = emitted.value();
            }
            ASSERT_TRUE(code.emit_return(0));
            auto function = code.finalize_immortal_function(&context.vm());
            ASSERT_FALSE(function.has_exception());
            caller_root = Optional<TValue<Function>>::some(function.value());
        }

        RegisterIndex pair_reg;
        uint32_t call_pc;
    };
}  // namespace

TEST_F(ExpandedMethodCallExecution, BytecodeDescribesPairAndTransportInputs)
{
    CodeObject *code = caller().extract()->code_object.extract();
    BytecodeDecoder decoder(*code);
    const auto &instructions = decoder.blocks().front().instructions();
    auto found = std::find_if(instructions.begin(), instructions.end(),
                              [&](const BytecodeInstruction &instruction) {
                                  return instruction.pc_offset() == call_pc;
                              });
    ASSERT_NE(instructions.end(), found);
    const BytecodeInstruction &call = *found;
    ASSERT_EQ(Bytecode::CallMethodExpanded, call.semantic_opcode());
    EXPECT_EQ(call_pc + 4, call.next_pc_offset());
    ASSERT_EQ(3u, call.operands().size());
    EXPECT_EQ(pair_reg, call.operands()[0].value);
    EXPECT_EQ(pair_reg - 2, call.operands()[1].value);
    EXPECT_EQ(BytecodeOperandKind::ExpandedCallCache, call.operands()[2].kind);
    ASSERT_EQ(4u, call.sources().size());
    EXPECT_EQ(pair_reg, call.sources()[0].frame_offset);
    EXPECT_EQ(pair_reg - 1, call.sources()[1].frame_offset);
    EXPECT_EQ(pair_reg - 2, call.sources()[2].frame_offset);
    EXPECT_EQ(pair_reg - 3, call.sources()[3].frame_offset);
    ASSERT_EQ(1u, call.destinations().size());
    EXPECT_TRUE(call.destinations()[0].is_accumulator());
    EXPECT_NE(nullptr, call.expanded_call_cache());
    EXPECT_NE(std::string::npos,
              fmt::format("{}", *code).find("CallMethodExpanded"));
}

TEST_F(ExpandedMethodCallExecution, BindsSavedOrCallableReceiverExactlyOnce)
{
    load(LR"(
def target(*args, flag): return args, flag

class Bound:
    method = target

class Plain: pass
plain = Plain()
plain.method = target

class Callable:
    def __call__(self, *args, flag): return (self, args, flag)

callable_value = Callable()
holder = Plain()
holder.method = callable_value

(Bound(), (7,), {'flag': 13}, plain, holder, callable_value, target)
)");
    auto invoke = [&](Value base) {
        return context.thread()->call_clovervm_function(caller(), base,
                                                        input(1), input(2));
    };
    constexpr size_t bound = 0;
    constexpr size_t plain = 3;
    for(size_t index: {bound, bound, plain, plain, bound})
    {
        Value result = invoke(input(index));
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        auto *values = native_cast<Tuple>(result);
        ASSERT_EQ(2u, values->size());
        EXPECT_EQ(Value::from_smi(13), values->item_unchecked(1));
        Value collected = values->item_unchecked(0);
        ASSERT_TRUE(has_native_layout<Tuple>(collected));
        auto *args = native_cast<Tuple>(collected);
        if(index == bound)
        {
            ASSERT_EQ(2u, args->size());
            EXPECT_EQ(input(bound), args->item_unchecked(0));
            EXPECT_EQ(Value::from_smi(7), args->item_unchecked(1));
        }
        else
        {
            EXPECT_EQ(input(1), collected);
        }
        EXPECT_EQ(input(6), Value::from_oop(cache().function));
        EXPECT_EQ(ReceiverBinding::None, cache().receiver_binding);
        ASSERT_NE(nullptr, cache().binding_plan);
        EXPECT_EQ(index == bound ? 2u : 1u,
                  cache().binding_plan->positional_count);
    }

    for(int i = 0; i < 2; ++i)
    {
        Value result = invoke(input(4));
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        auto *values = native_cast<Tuple>(result);
        ASSERT_EQ(3u, values->size());
        EXPECT_EQ(input(5), values->item_unchecked(0));
        EXPECT_EQ(input(1), values->item_unchecked(1));
        EXPECT_EQ(Value::from_smi(13), values->item_unchecked(2));
        EXPECT_EQ(ReceiverBinding::PrependCallable, cache().receiver_binding);
        ASSERT_NE(nullptr, cache().binding_plan);
        EXPECT_EQ(2u, cache().binding_plan->positional_count);
    }
}

TEST_F(ExpandedMethodCallExecution, ReusesTransportAfterBindingOnlySelf)
{
    load(LR"(
class C:
    def method(self, *args, **kwargs): return self, args, kwargs
base = C()
args = (7, 8)
keywords = {'flag': 13}
def check(result):
    return result[0] is base and result[1] is args and result[2] is keywords
(base, args, keywords, check)
)");
    check();
    check();
}

TEST_F(ExpandedMethodCallExecution, RejectsNonStringKeywordTransportAtCallEntry)
{
    load(LR"(
entered = False
class C:
    def method(self, **kwargs):
        global entered
        entered = True
def check(): return not entered
(C(), (), {42: 1}, check)
)");
    ASSERT_TRUE(call().is_exception_marker());
    auto exception = context.thread()->pending_exception_object();
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              exception.extract()->get_shape()->get_class());
    EXPECT_EQ(std::wstring(L"keywords must be strings"),
              string_as_wchar_t(test::native_exception_message(exception)));
    context.thread()->clear_pending_exception();
    EXPECT_EQ(Value::True(),
              context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(input(3))));
}

TEST_F(ExpandedCallExecution, AppliesPositionalsKeywordsDefaultsAndCollectors)
{
    load(LR"(
def f(a, b=2, *args, c, d=4, **rest): return a, b, args, c, d, rest
def check(result):
    return result[0] == 1 and result[1] == 2 and result[2] == () and result[3] == 3 and result[4] == 4 and result[5]['extra'] == 5
(f, (1,), {'c': 3, 'extra': 5}, check)
)");
    check();
    check();
}

TEST_F(ExpandedCallExecution, PacksOnlyThePositionalSuffix)
{
    load(LR"(
def f(a, *args, b=9): return a, args, b
def check(result): return result[0] == 1 and result[1] == (2, 3) and result[2] == 9
(f, (1, 2, 3), {}, check)
)");
    check();
}

TEST_F(ExpandedCallExecution, PureCollectorsReceiveBothOriginalContainers)
{
    load(LR"(
def f(*args, **rest): return args, rest
args = (1, 2)
keys = {'x': 3}
def check(result): return result[0] is args and result[1] is keys
(f, args, keys, check)
)");
    check();
    const auto &cache = caller()
                            .extract()
                            ->code_object.extract()
                            ->inline_caches.expanded_call_caches[0];
    ASSERT_NE(nullptr, cache.adaptation_entry);
    const ExpandedCallAdaptation kind =
        expanded_adaptation_kind(cache.adaptation_entry);
    EXPECT_EQ(ExpandedCallAdaptation::Direct, kind);
    EXPECT_EQ(cache.adaptation_entry, expanded_adaptation_entry(kind));
    EXPECT_EQ(nullptr, cache.binding_plan);
}

TEST_F(ExpandedCallExecution,
       ReusesTransportWithNamedPositionalAndDefaultParameters)
{
    load(LR"(
def f(a, b=9, **rest): return a, b, rest
keys = {'x': 3}
def check(result): return result[0] == 1 and result[1] == 9 and result[2] is keys
(f, (1,), keys, check)
)");
    check();
}

TEST_F(ExpandedCallExecution, BuildsFreshLeftoversPreservingKeysAndOrder)
{
    load(LR"(
key = 'xextra'[1:]
keys = {'a': 1, key: 2, 'last': 3}
def f(a, **rest): return a, rest
def check(result):
    rest = result[1]
    names = []
    for name in rest.keys(): names.append(name)
    return result[0] == 1 and rest is not keys and len(keys) == 3 and len(rest) == 2 and names[0] is key and names[1] == 'last' and rest[key] == 2
(f, (), keys, check)
)");
    check();
}

TEST_F(ExpandedCallExecution, AllMatchedKeywordsProduceFreshEmptyCollector)
{
    load(LR"(
keys = {'a': 1}
def f(a, **rest): return a, rest
def check(result): return result[0] == 1 and len(result[1]) == 0 and result[1] is not keys and len(keys) == 1
(f, (), keys, check)
)");
    check();
}

TEST_F(ExpandedCallExecution, NonStringKeywordsNeverEnterPureCollector)
{
    load(LR"(
entered = False
def f(*args, **rest):
    global entered
    entered = True
def check(): return not entered
(f, (), {42: 1}, check)
)");
    EXPECT_TRUE(call().is_exception_marker());
    EXPECT_EQ(context.thread()->class_for_builtin_name(L"TypeError"),
              context.thread()
                  ->pending_exception_object()
                  .extract()
                  ->get_shape()
                  ->get_class());
    context.thread()->clear_pending_exception();
    EXPECT_EQ(Value::True(),
              context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(input(3))));
}

TEST_F(ExpandedCallExecution, SupportsInitAndNewOnlyConstructorThunks)
{
    load(LR"(
class C:
    def __init__(self, a, *, b=7): self.value = a + b
def check(result): return isinstance(result, C) and result.value == 10
(C, (), {'a': 3}, check)
)");
    check();
    check();
    load(LR"(
class C:
    def __new__(cls, a, *, b=7): return a + b
def check(result): return result == 10
(C, (3,), {}, check)
)");
    check();
}

TEST_F(ExpandedCallExecution, ConstructorLookupInvalidatesAfterInitReplacement)
{
    load(LR"(
class C:
    def __init__(self, a): self.value = a
def replace():
    def init(self, *, b): self.value = b + 10
    C.__init__ = init
def verify(value): return value.value == 14
(C, (), {'a': 3}, replace, verify)
)");
    StackRoot<Value> first(context.thread(), call());
    ASSERT_FALSE(first.value().is_exception_marker());
    EXPECT_EQ(Value::None(),
              context.thread()->call_clovervm_function(
                  TValue<Function>::from_value_assumed(input(3))));
    StackRoot<TValue<Dict>> keys(
        context.thread(),
        context.thread()->make_object_value<Dict>(context.thread()));
    keys.extract()->string_keyed_insert(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"b"),
        Value::from_smi(4));
    StackRoot<Value> second(
        context.thread(), context.thread()->call_clovervm_function(
                              caller(), input(0), input(1), keys.raw_value()));
    ASSERT_FALSE(second.value().is_exception_marker());
    EXPECT_NE(first.value(), second.value());
    EXPECT_EQ(Value::True(), context.thread()->call_clovervm_function(
                                 TValue<Function>::from_value_assumed(input(4)),
                                 second.value()));
    const auto &cache = caller()
                            .extract()
                            ->code_object.extract()
                            ->inline_caches.expanded_call_caches[0];
    EXPECT_EQ(CallTargetGuardKind::ExactCallable, cache.guard.kind);
    ASSERT_NE(nullptr, cache.guard.validity_cell);
    EXPECT_TRUE(cache.guard.validity_cell->is_valid());
}

TEST_F(ExpandedCallExecution, BindingAndCalleeExceptionsUnwindToPythonCaller)
{
    load(LR"(
def target(a): raise KeyError('callee failed')
def outer():
    live = [10, 20]
    try:
        expanded(target, (), {'wrong': 3})
    except TypeError as caught:
        assert str(caught) == 'invalid keyword argument'
    else:
        assert False
    try:
        expanded(target, (1,), {})
    except KeyError:
        pass
    else:
        assert False
    return live[0] + live[1]
def check(result): return result == 30
(outer, (), {}, check)
)");
    install_expanded_binding(TValue<Function>::from_value_assumed(input(0)));
    check();
}

TEST_F(ExpandedCallExecution, BytecodeMetadataDescribesAdjacentInputsAndCache)
{
    CodeObject *code = caller().extract()->code_object.extract();
    EXPECT_EQ(2u, code->n_temporaries);
    BytecodeDecoder decoder(*code);
    bool found = false;
    for(const auto &block: decoder.blocks())
    {
        for(const auto &instruction: block.instructions())
        {
            if(instruction.semantic_opcode() != Bytecode::CallExpanded)
                continue;
            found = true;
            EXPECT_EQ(4u,
                      instruction.next_pc_offset() - instruction.pc_offset());
            ASSERT_EQ(3u, instruction.operands().size());
            EXPECT_EQ(parameter_register(0), instruction.operands()[0].value);
            EXPECT_EQ(local_register(0), instruction.operands()[1].value);
            EXPECT_EQ(BytecodeOperandKind::ExpandedCallCache,
                      instruction.operands()[2].kind);
            EXPECT_EQ(3u, instruction.sources().size());
            EXPECT_EQ(1u, instruction.destinations().size());
            EXPECT_NE(nullptr, instruction.expanded_call_cache());
        }
    }
    EXPECT_TRUE(found);
    EXPECT_NE(std::string::npos, fmt::format("{}", *code).find("CallExpanded"));
}

TEST_F(ExpandedCallExecution, RemembersCallerOnTargetAndPlanInstallationOnly)
{
    load(LR"(
def f(a=1, b=2): return a
(f, (), {'a': 3}, {'b': 4})
)");
    auto generation = [&] {
        return caller().extract()->code_object.extract()->generation_state();
    };
    ASSERT_TRUE(context.collect_at_safepoint());
    ASSERT_EQ(HeapGenerationState::Old, generation());
    ASSERT_EQ(Value::from_smi(3), call());
    EXPECT_EQ(HeapGenerationState::OldRemembered, generation());

    ASSERT_TRUE(context.collect_at_safepoint());
    ASSERT_NE(nullptr, cache().binding_plan);
    ASSERT_EQ(Value::from_smi(3), call());
    EXPECT_EQ(HeapGenerationState::Old, generation());

    // Same target, different keyword names. Only the plan is replaced.
    ASSERT_EQ(Value::from_smi(1), context.thread()->call_clovervm_function(
                                      caller(), input(0), input(1), input(3)));
    EXPECT_EQ(HeapGenerationState::OldRemembered, generation());
}

TEST_F(ExpandedCallExecution, PlanHitsReuseStorageAndReadCurrentDefaults)
{
    load(LR"(
def f(a, b=2): return a + b
(f, (), {'a': 3})
)");
    EXPECT_EQ(Value::from_smi(5), call());
    auto *installed = cache().binding_plan.get();
    ASSERT_NE(nullptr, installed);
    EXPECT_EQ(Value::from_smi(5), call());
    EXPECT_EQ(installed, cache().binding_plan.get());
    input(2).get_ptr<Dict>()->string_keyed_insert(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"a"),
        Value::from_smi(7));
    EXPECT_EQ(Value::from_smi(9), call());
    EXPECT_EQ(installed, cache().binding_plan.get());
    StackRoot<TValue<Tuple>> defaults(
        context.thread(), context.thread()->make_object_value<Tuple>(1));
    defaults.extract()->initialize_item_unchecked(context.thread(), 0,
                                                  Value::from_smi(10));
    input(0).get_ptr<Function>()->default_parameters =
        Optional<TValue<Tuple>>::some(defaults.value());
    EXPECT_EQ(Value::from_smi(17), call());
    EXPECT_EQ(installed, cache().binding_plan.get());
}

TEST_F(ExpandedCallExecution, CacheCopiesOwnIndependentPlansAndNames)
{
    load(LR"(
def f(a): return a
(f, (), {'xa'[1:]: 3})
)");
    EXPECT_EQ(Value::from_smi(3), call());
    ASSERT_NE(nullptr, cache().binding_plan);
    CodeObject *code = caller().extract()->code_object.extract();
    InlineCacheTables copied = code->inline_caches;
    auto &clone = copied.expanded_call_caches[0];
    ASSERT_NE(nullptr, clone.binding_plan);
    ASSERT_NE(nullptr, cache().adaptation_entry);
    EXPECT_EQ(cache().adaptation_entry, clone.adaptation_entry);
    EXPECT_NE(cache().binding_plan.get(), clone.binding_plan.get());
    EXPECT_EQ(cache().binding_plan->keyword_names[0].value(),
              clone.binding_plan->keyword_names[0].value());
    EXPECT_EQ(cache().binding_plan->plan.keyword_destinations,
              clone.binding_plan->plan.keyword_destinations);
    ExpandedCallInlineCache assigned;
    assigned = clone;
    EXPECT_EQ(clone.adaptation_entry, assigned.adaptation_entry);
    EXPECT_NE(assigned.binding_plan.get(), clone.binding_plan.get());
    BytecodeDecoder decoder(*code);
    code->inline_caches.clear();
    EXPECT_EQ(nullptr, cache().adaptation_entry);
    EXPECT_EQ(nullptr, cache().binding_plan);
    EXPECT_TRUE(expanded_call_cached_plan_matches(
        context.thread(), *clone.binding_plan, 0,
        TValue<Dict>::from_value_assumed(input(2))));
    for(const auto &block: decoder.blocks())
    {
        for(const auto &instruction: block.instructions())
        {
            if(instruction.semantic_opcode() == Bytecode::CallExpanded)
            {
                EXPECT_NE(nullptr,
                          instruction.expanded_call_cache()->binding_plan);
            }
        }
    }
    assigned = ExpandedCallInlineCache{};
    EXPECT_EQ(nullptr, assigned.binding_plan);
    EXPECT_EQ(Value::from_smi(3), call());
}

TEST_F(ExpandedCallExecution, InvalidKeywordsPreserveTheCachedPlan)
{
    load(LR"(
def f(a): return a
(f, (), {'a': 3}, {1: 9}, {'wrong': 8}, {'xa'[1:]: 7})
)");
    EXPECT_EQ(Value::from_smi(3), call());
    auto *installed = cache().binding_plan.get();
    ASSERT_NE(nullptr, installed);
    const wchar_t *messages[] = {L"keywords must be strings",
                                 L"invalid keyword argument"};
    for(size_t i = 0; i < 2; ++i)
    {
        EXPECT_TRUE(context.thread()
                        ->call_clovervm_function(caller(), input(0), input(1),
                                                 input(3 + i))
                        .is_exception_marker());
        EXPECT_EQ(std::wstring(messages[i]),
                  string_as_wchar_t(test::native_exception_message(
                      context.thread()->pending_exception_object())));
        context.thread()->clear_pending_exception();
        EXPECT_EQ(installed, cache().binding_plan.get());
    }
    EXPECT_EQ(Value::from_smi(7), context.thread()->call_clovervm_function(
                                      caller(), input(0), input(1), input(5)));
    EXPECT_EQ(installed, cache().binding_plan.get());
}

TEST_F(ExpandedCallExecution, TargetReplacementDropsPlanBeforePureCollectorCall)
{
    load(LR"(
def f(a): return a
def collect(*args, **kwargs): return kwargs['a'] + 10
(f, (), {'a': 3}, collect)
)");
    EXPECT_EQ(Value::from_smi(3), call());
    ASSERT_NE(nullptr, cache().adaptation_entry);
    const ExpandedCallAdaptation kind =
        expanded_adaptation_kind(cache().adaptation_entry);
    EXPECT_EQ(ExpandedCallAdaptation::General, kind);
    EXPECT_EQ(cache().adaptation_entry, expanded_adaptation_entry(kind));
    ASSERT_NE(nullptr, cache().binding_plan);
    EXPECT_EQ(Value::from_smi(13), context.thread()->call_clovervm_function(
                                       caller(), input(3), input(1), input(2)));
    EXPECT_EQ(nullptr, cache().binding_plan);
    EXPECT_EQ(Value::from_smi(3), call());
    EXPECT_NE(nullptr, cache().binding_plan);
}

TEST_F(ExpandedCallExecution, SameFunctionReselectsEntryWhenReceiverChanges)
{
    load(LR"(
def collect(*args, **kw): return args
class Bound: m = collect
class Unbound: pass
bound = Bound()
unbound = Unbound()
unbound.m = collect
values = (1, 2)
def invoke(obj): return obj.m(*values)
(invoke, bound, unbound, values, collect)
)");
    auto invoke = [&](size_t index) {
        return context.thread()->call_clovervm_function(
            TValue<Function>::from_value_assumed(input(0)), input(index));
    };
    auto &site = input(0)
                     .get_ptr<Function>()
                     ->code_object.extract()
                     ->inline_caches.expanded_call_caches.at(0);
    EXPECT_EQ(input(3), invoke(2));
    AdaptationEntry direct = site.adaptation_entry;
    ASSERT_NE(nullptr, direct);
    EXPECT_EQ(nullptr, site.binding_plan);
    EXPECT_EQ(input(4).get_ptr<Function>(), site.function);

    for(int i = 0; i < 2; ++i)
    {
        Value result = invoke(1);
        ASSERT_TRUE(has_native_layout<Tuple>(result));
        Tuple *args = result.get_ptr<Tuple>();
        ASSERT_EQ(3, args->size());
        EXPECT_EQ(input(1), args->item_unchecked(0));
        EXPECT_EQ(Value::from_smi(1), args->item_unchecked(1));
        EXPECT_EQ(Value::from_smi(2), args->item_unchecked(2));
        EXPECT_EQ(input(4).get_ptr<Function>(), site.function);
        EXPECT_NE(direct, site.adaptation_entry);
        EXPECT_NE(nullptr, site.binding_plan);
    }
    EXPECT_EQ(input(3), invoke(2));
    EXPECT_EQ(direct, site.adaptation_entry);
    EXPECT_EQ(nullptr, site.binding_plan);
}

TEST_F(ExpandedCallExecution, CallableInstancePrependsItselfBeforePackingArgs)
{
    load(LR"(
class C:
    def __call__(*args, **kw): return args[0]
(C(), (), {})
)");
    for(int i = 0; i < 2; ++i)
    {
        EXPECT_EQ(input(0), call());
        EXPECT_NE(nullptr, cache().binding_plan);
    }
}

TEST_F(ExpandedCallExecution, CachedCallableStillBindsChangingCountsAndNames)
{
    load(LR"(
def f(a=1, b=2): return a + b
(f, (), {'a': 3})
)");
    EXPECT_EQ(Value::from_smi(5), call());
    StackRoot<TValue<Tuple>> positional(
        context.thread(), context.thread()->make_object_value<Tuple>(1));
    positional.extract()->initialize_item_unchecked(context.thread(), 0,
                                                    Value::from_smi(7));
    StackRoot<TValue<Dict>> keywords(
        context.thread(),
        context.thread()->make_object_value<Dict>(context.thread()));
    keywords.extract()->string_keyed_insert(
        context.thread(),
        context.vm().get_or_create_interned_string_value(L"b"),
        Value::from_smi(8));
    EXPECT_EQ(Value::from_smi(15),
              context.thread()->call_clovervm_function(caller(), input(0),
                                                       positional.raw_value(),
                                                       keywords.raw_value()));
}

namespace
{
    class ExpandedCallSyntax : public testing::Test
    {
    protected:
        void run(const wchar_t *source)
        {
            Value result = context.run_file(source);
            if(result.is_exception_marker())
            {
                auto exception = context.thread()->pending_exception_object();
                FAIL() << string_as_wchar_t(exception.extract()
                                                ->get_shape()
                                                ->get_class()
                                                ->get_name())
                       << L": "
                       << string_as_wchar_t(
                              test::native_exception_message(exception));
            }
            EXPECT_EQ(Value::True(), result);
        }
        test::VmTestContext context;
        ThreadState::ActivationScope activation{context.thread()};
    };
}  // namespace

TEST_F(ExpandedCallSyntax, MixedRepeatedSourcesBindNormally)
{
    run(LR"(
def f(a, b, *rest, c=5, **kw):
    assert a == 1 and b == 2
    assert rest == (3, 4) and c == 6
    assert len(kw) == 2 and kw['x'] == 7 and kw['y'] == 8
f(1, *[2, 3], 4, *(), c=6, **{'x': 7}, y=8)
True
)");
}

TEST_F(ExpandedCallSyntax,
       PureCollectorsReuseExactTupleAndFreshKeywordTransport)
{
    run(LR"(
def args_only(*args, **kw): return args, kw
values = (1, 2)
source = {'x': 3}
first = args_only(*values, **source)
assert first[0] is values
assert first[1] is not source and first[1]['x'] == 3
second = args_only(*values)
third = args_only(*values)
assert second[0] is values and len(second[1]) == 0
assert second[1] is not third[1]
assert args_only(**{})[0] == ()
True
)");
}

TEST_F(ExpandedCallSyntax, GenericMappingFetchesOriginalKeysAndStoresExactNames)
{
    run(LR"(
class S(str):
    def __str__(self): raise AssertionError('keyword str hook')
    def __hash__(self): raise AssertionError('keyword hash hook')
    def __eq__(self, other): raise AssertionError('keyword equality hook')
key = S('extra')
events = []
class Mapping:
    def keys(self):
        events.append('keys')
        return ['a', key]
    def __getitem__(self, name):
        if name is key:
            events.append('original')
            return 2
        assert name == 'a'
        events.append('a')
        return 1
def f(a, **rest): return a, rest
result = f(**Mapping())
assert result[0] == 1 and result[1]['extra'] == 2
assert next(iter(result[1])).__class__ is str
assert events == ['keys', 'a', 'original']
True
)");
}

TEST_F(ExpandedCallSyntax, ExactDictKeywordNamesNormalizeInBuildAndMerge)
{
    run(LR"(
armed = False
class S(str):
    def __hash__(self):
        assert not armed
        return 173
    def __eq__(self, other): raise AssertionError('keyword equality hook')
    def __str__(self): raise AssertionError('keyword str hook')
key = S('flag')
source = {key: 7}
armed = True
def named(*, flag): return flag
def collect(**kw): return kw
assert named(**source) == 7
for result in (collect(**source), collect(other=3, **source)):
    assert result['flag'] == 7
    for name in result:
        assert name.__class__ is str and name is not key
assert next(iter(source)) is key
True
)");
}

TEST_F(ExpandedCallSyntax, NormalizedKeywordDuplicatesFailDuringPreparation)
{
    run(LR"(
events = []
class First(str):
    def __hash__(self): return 11
class Second(str):
    def __hash__(self): return 22
first = First('flag')
second = Second('flag')
source = {first: 1, second: 2}
assert len(source) == 2
class Mapping:
    def keys(self): return [first, second]
    def __getitem__(self, key):
        assert key is first
        events.append('first value')
        return 1
def later():
    events.append('later source')
    return {}
def f(**kw): raise AssertionError('callee entered')
def first_source(): f(**source, **later())
def two_sources(): f(**{first: 1}, **{second: 2}, **later())
def explicit_name(): f(**{first: 1}, flag=2, **later())
def generic_source(): f(**Mapping(), **later())
for call in (first_source, two_sources, explicit_name, generic_source):
    try:
        call()
    except TypeError as caught:
        assert "multiple values for keyword argument 'flag'" in str(caught)
    else:
        assert False
assert events == ['first value']
True
)");
}

TEST_F(ExpandedCallSyntax, LoneStarIsEvaluatedEarlyButIteratedAfterKeywords)
{
    run(LR"(
events = []
class I:
    def __iter__(self):
        events.append('iterate')
        return iter((1,))
def source():
    events.append('source')
    return I()
def keyword():
    events.append('keyword')
    return 2
def f(*args, **kw): return args, kw
result = f(*source(), k=keyword())
assert result[0] == (1,) and result[1]['k'] == 2
assert events == ['source', 'keyword', 'iterate']
events.clear()
result = f(k=keyword(), *source())
assert events == ['source', 'keyword', 'iterate']
True
)");
}

TEST_F(ExpandedCallSyntax, MixedStarsAreIteratedBeforeKeywordEvaluation)
{
    run(LR"(
events = []
class I:
    def __init__(self, name): self.name = name
    def __iter__(self):
        events.append(self.name)
        return iter((1,))
def keyword():
    events.append('keyword')
    return 2
def f(*args, **kw): return args
assert f(0, *I('first'), k=keyword()) == (0, 1)
assert events == ['first', 'keyword']
events.clear()
assert f(*I('first'), k=keyword(), *I('second')) == (1, 1)
assert events == ['first', 'second', 'keyword']
True
)");
}

TEST_F(ExpandedCallSyntax,
       ExplicitKeywordRunIsEvaluatedBeforeDuplicateInsertion)
{
    run(LR"(
events = []
def value(name):
    events.append(name)
    return 1
def later():
    events.append('later')
    return {}
def f(**kw): pass
try:
    f(**{'a': 0}, a=value('a'), b=value('b'), **later())
except TypeError:
    pass
else:
    assert False
assert events == ['a', 'b']
True
)");
}

TEST_F(ExpandedCallSyntax, MappingDuplicateStopsBeforeLaterKeywordSources)
{
    run(LR"(
events = []
def later():
    events.append('later')
    return 1
def f(**kw): pass
try:
    f(**{'a': 0}, **{'a': 1}, b=later())
except TypeError:
    pass
else:
    assert False
assert events == []
True
)");
}

TEST_F(ExpandedCallSyntax,
       NonStringValidationIsDeferredUntilAfterKeywordConstruction)
{
    run(LR"(
events = []
def later():
    events.append('later')
    return 1
def failure(): raise ValueError('later mapping error')
def collect(*args, **kw): pass
def named(a=1, **kw): pass
class C:
    def m(self, **kw): pass
obj = C()
try:
    collect(**{42: 0}, b=later())
except TypeError as error:
    assert str(error) == 'keywords must be strings'
else:
    assert False
assert events == ['later']
try:
    named(**{42: 0}, **failure())
except ValueError:
    pass
else:
    assert False
try:
    obj.m(**{42: 0}, b=later())
except TypeError as error:
    assert str(error) == 'keywords must be strings'
else:
    assert False
assert events == ['later', 'later']
target = 1
try:
    target(**{42: 0})
except TypeError as error:
    assert str(error) == 'object is not callable'
else:
    assert False
True
)");
}

TEST_F(ExpandedCallSyntax, IterationFailureTimingDependsOnLoneOrMixedStar)
{
    run(LR"(
events = []
class Broken:
    def __iter__(self): raise ValueError('broken iterator')
def keyword():
    events.append('keyword')
    return 1
def f(*args, **kw): pass
try:
    f(*Broken(), k=keyword())
except ValueError:
    pass
else:
    assert False
assert events == ['keyword']
events.clear()
try:
    f(0, *Broken(), k=keyword())
except ValueError:
    pass
else:
    assert False
assert events == []
True
)");
}

TEST_F(ExpandedCallSyntax, ConstructorsDefaultsAndPositionalOnlyParameters)
{
    run(LR"(
class C:
    def __init__(self, a, /, *, b=7): self.value = a + b
assert C(*[3], **{}).value == 10
assert C(*[3], **{'b': 4}).value == 7
class N:
    def __new__(cls, a, *, b=7): return a + b
assert N(*[3], **{} ) == 10
def f(a, /, **rest): return a, rest
result = f(*[3], **{'a': 4})
assert result[0] == 3 and result[1]['a'] == 4
True
)");
}

TEST_F(ExpandedCallSyntax, ListSubclassUsesItsIteratorAndEmptySourcesWork)
{
    run(LR"(
class L(list):
    def __iter__(self): return iter((9,))
def f(*args, **kw): return args
assert f(*L()) == (9,)
assert f(*(), *[], **{}, **{}) == ()
assert f(1, 2, **{}) == (1, 2)
True
)");
}

TEST_F(ExpandedCallSyntax, StarredReadPrecedesKeywordWalrusAssignment)
{
    run(LR"(
def f(*args, **kw): raise AssertionError('callee must not run')
def unbound():
    return f(k=(x := 1), *(x,))
try:
    unbound()
except NameError as error:
    # Clover currently reports unbound locals as NameError.
    assert 'x' in error.args[0]
else:
    assert False
True
)");
}

TEST_F(ExpandedCallSyntax, StarredWalrusAssignmentPrecedesKeywordRead)
{
    run(LR"(
def f(*args, **kw): return args, kw
def assigned():
    result = f(k=x, *((x := 2),))
    assert x == 2
    return result
result = assigned()
assert result[0] == (2,) and result[1]['k'] == 2
True
)");
}

TEST_F(ExpandedCallSyntax, MethodsBindReceiverPositionalsKeywordsAndDefaults)
{
    run(LR"(
class C:
    def m(self, a, b=2, *args, c=3, **kw):
        assert self is obj
        return a, b, args, c, kw
obj = C()
result = obj.m(1, *[2, 4], c=5, **{'extra': 6})
assert result[0] == 1 and result[1] == 2 and result[2] == (4,)
assert result[3] == 5 and result[4]['extra'] == 6
assert obj.m(*[1])[1] == 2
True
)");
}

TEST_F(ExpandedCallSyntax, MethodsReuseTheTupleSuffixAfterSelf)
{
    run(LR"(
class C:
    def m(self, *args, **kw): return args, kw
obj = C()
values = (1, 2)
source = {'x': 3}
result = obj.m(*values, **source)
assert result[0] is values
assert result[1] is not source and result[1]['x'] == 3
True
)");
}

TEST_F(ExpandedCallSyntax, InstanceAndModuleAttributesDoNotAcquireSelf)
{
    run(LR"(
def plain(a, *, b=7): return a + b
class C: pass
obj = C()
obj.m = plain
assert obj.m(*[3], **{'b': 4}) == 7
import math
assert math.sqrt(*(9,)) == 3
True
)");
}

TEST_F(ExpandedCallSyntax, InheritedMethodCacheObservesReplacementAndDeletion)
{
    run(LR"(
class Base:
    def m(self, a): return a + 1
class C(Base): pass
obj = C()
def call(): return obj.m(*(3,))
assert call() == 4
def replacement(self, a): return a + 10
C.m = replacement
assert call() == 13
del C.m
assert call() == 4
True
)");
}

TEST_F(ExpandedCallSyntax, MethodSelfConflictsAndPositionalOnlyNames)
{
    run(LR"(
class C:
    def m(self, **rest): return rest
obj = C()
try:
    obj.m(*(), self=1)
except TypeError:
    pass
else:
    assert False
class P:
    def m(self, /, **rest): return rest
assert P().m(*(), self=2)['self'] == 2
True
)");
}

TEST_F(ExpandedCallSyntax, MethodLookupPrecedesAllArgumentForms)
{
    run(LR"(
events = []
class C: pass
class Inner:
    def m(self, value): return value + 1
obj = C()
inner = Inner()
def original(self, value): return ('old', value)
def replacement(self, value): return ('new', value)
def arguments():
    events.append('arguments')
    C.m = replacement
    return 4
def positional(target, arg): return target.m(arg())
def keyword(target, arg): return target.m(value=arg())
def expanded(target, arg): return target.m(*(arg(),))
def inner_arg(): return 8
def selected(value): return ('getter', value)
def getter(self):
    events.append('getter')
    assert invoke(inner, inner_arg) == 9
    return selected
def failing_getter(self): raise ValueError('getter failed')

for invoke in (positional, keyword, expanded):
    try:
        invoke(obj, arguments)
    except AttributeError:
        pass
    else:
        assert False
    assert events == []

    C.m = original
    assert invoke(obj, arguments) == ('old', 4)
    assert invoke(obj, arguments) == ('new', 4)
    assert events == ['arguments', 'arguments']
    events.clear()

    C.m = property(getter)
    assert invoke(obj, arguments) == ('getter', 4)
    assert events == ['getter', 'arguments']
    events.clear()

    C.m = property(failing_getter)
    try:
        invoke(obj, arguments)
    except ValueError:
        pass
    else:
        assert False
    assert events == []

    C.m = None
    try:
        invoke(obj, arguments)
    except TypeError:
        pass
    else:
        assert False
    assert events == ['arguments']
    events.clear()
    del C.m
True
)");
}

TEST_F(ExpandedCallSyntax, MethodKeywordPreparationCanReenterTheSameSite)
{
    run(LR"(
class C:
    def __init__(self, offset): self.offset = offset
    def m(self, a): return a + self.offset
outer = C(10)
inner = C(100)
def invoke(obj, keywords): return obj.m(**keywords)
class S(str):
    def __eq__(self, other): raise AssertionError('keyword equality hook')
key = S('a')
class Mapping:
    def keys(self): return [key]
    def __getitem__(self, name):
        assert name is key
        assert invoke(inner, {'a': 8}) == 108
        return 3
assert invoke(outer, Mapping()) == 13
True
)");
}

TEST_F(ExpandedCallSyntax, MethodExceptionsUnwindWithoutEnteringTheCalleeEarly)
{
    run(LR"(
entered = False
error = ValueError('keyword lookup failed')
class C:
    def m(self, a):
        global entered
        entered = True
        raise KeyError('callee failed')
class Mapping:
    def keys(self): return ['a']
    def __getitem__(self, key): raise error
obj = C()
try:
    obj.m(**Mapping())
except ValueError as caught:
    assert caught is error
else:
    assert False
assert not entered
try:
    obj.m(*(3,))
except KeyError:
    pass
else:
    assert False
assert entered
True
)");
}

TEST_F(ExpandedCallSyntax, BuiltinMethodsAndNoneReceiverSupportExpansion)
{
    run(LR"(
values = []
values.append(*[3])
values.extend(*[[4, 5]])
assert values == [3, 4, 5]
assert {'a': 7}.get(*['a']) == 7
assert None.__repr__(*()) == 'None'
True
)");
}
